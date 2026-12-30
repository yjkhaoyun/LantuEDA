/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <unordered_set>

#include <wx/app.h>
#include <wx/toplevel.h>

#include <pcb_edit_frame.h>
#include <pcbnew_settings.h>
#include <dialog_update_pcb.h>
#include <ratsnest/ratsnest_data.h>
#include "widgets/wx_html_report_panel.h"
#include <reporter.h>
#include <netlist_reader/pcb_netlist.h>
#include <netlist_reader/board_netlist_updater.h>
#include <pcb_group.h>
#include <tool/tool_manager.h>
#include <tools/pcb_actions.h>
#include <tools/pcb_selection_tool.h>
#include <view/view_controls.h>
#include <kiface_base.h>
#include <kiplatform/ui.h>


namespace
{

// LantuEDA 单窗口多标签协同：与 pcb_edit_frame.cpp / kicad_manager_frame.cpp 保持一致的切页事件 ID
constexpr int ID_LANTU_ACTIVATE_TAB = 59901;

// 记录已点击过「更新 PCB」的弹窗实例（免改 dialog_update_pcb.h，避免触发多余重编）
static std::unordered_set<const DIALOG_UPDATE_PCB*> s_appliedUpdateDialogs;


static void activateLantuPcbTab( wxWindow* aFrame, bool aSynchronous )
{
    if( !aFrame || !wxTheApp )
        return;

    wxWindow* targetTop = nullptr;

    for( wxWindow* win : wxTopLevelWindows )
    {
        if( auto* edaFrame = dynamic_cast<EDA_BASE_FRAME*>( win );
            edaFrame && edaFrame->IsType( KICAD_MAIN_FRAME_T ) )
        {
            targetTop = edaFrame;
            break;
        }
    }

    if( !targetTop )
        targetTop = wxTheApp->GetTopWindow();

    if( targetTop && targetTop != aFrame )
    {
        wxCommandEvent evt( wxEVT_MENU, ID_LANTU_ACTIVATE_TAB );
        evt.SetClientData( aFrame );

        if( aSynchronous )
            targetTop->GetEventHandler()->ProcessEvent( evt );
        else
            wxPostEvent( targetTop, evt );
    }
}


static bool hasUpdateErrors( WX_HTML_REPORT_PANEL* aPanel )
{
    if( !aPanel )
        return false;

    auto check = []( auto* aReportPanel ) -> bool
    {
        if constexpr( requires { aReportPanel->Count( RPT_SEVERITY_ERROR ); } )
            return aReportPanel->Count( RPT_SEVERITY_ERROR ) > 0;
        else if constexpr( requires { aReportPanel->HasErrors(); } )
            return aReportPanel->HasErrors();
        else if constexpr( requires { aReportPanel->GetErrorCount(); } )
            return aReportPanel->GetErrorCount() > 0;
        else
            return false;
    };

    return check( aPanel );
}


static void closeUpdateDialogOk( DIALOG_UPDATE_PCB* aDialog )
{
    if( !aDialog )
        return;

    auto doClose = []( auto* aDlg )
    {
        if constexpr( requires { aDlg->IsQuasiModal(); aDlg->EndQuasiModal( wxID_OK ); } )
        {
            if( aDlg->IsQuasiModal() )
            {
                aDlg->EndQuasiModal( wxID_OK );
                return;
            }
        }

        if( aDlg->IsModal() )
            aDlg->EndModal( wxID_OK );
        else
            aDlg->Close();
    };

    doClose( aDialog );
}

} // namespace


DIALOG_UPDATE_PCB::DIALOG_UPDATE_PCB( PCB_EDIT_FRAME* aParent, NETLIST* aNetlist ) :
    DIALOG_UPDATE_PCB_BASE( aParent ),
    m_frame( aParent ),
    m_netlist( aNetlist ),
    m_initialized( false )
{
    m_messagePanel->SetLabel( _("Changes to Be Applied") );
    m_messagePanel->SetFileName( Prj().GetProjectPath() + wxT( "report.txt" ) );
    m_messagePanel->SetLazyUpdate( true );
    m_netlist->SortByReference();

    m_messagePanel->GetSizer()->SetSizeHints( this );
    m_messagePanel->Layout();

    SetupStandardButtons( { { wxID_OK,     _( "Update PCB" ) },
                            { wxID_CANCEL, _( "Close" )      } } );

    m_cbApplyDesignBlockLayouts->Enable( m_cbTransferGroups->GetValue() );

    finishDialogSettings();

    m_initialized = true;
}


DIALOG_UPDATE_PCB::~DIALOG_UPDATE_PCB()
{
    const bool appliedUpdate = ( s_appliedUpdateDialogs.erase( this ) > 0 );

    if( appliedUpdate && m_frame )
    {
        // 1. 弹窗关闭后立即同步切到 PCB 标签页，确保下方的 Move 拖拽与画布聚焦直接落在可见 PCB 上
        if( Kiface().IsSingle() )
            m_frame->Raise();
        else
            activateLantuPcbTab( m_frame, true );

        if( wxWindow* canvas = m_frame->GetCanvas() )
            canvas->SetFocus();

        // 2. 下一帧再异步加固一次切页与聚焦，防止 Windows 退出模态循环时把焦点回弹回原理图标签页
        PCB_EDIT_FRAME* pcbFrame = m_frame;
        pcbFrame->CallAfter( [pcbFrame]()
        {
            if( Kiface().IsSingle() )
                pcbFrame->Raise();
            else
                activateLantuPcbTab( pcbFrame, false );

            if( wxWindow* canvas = pcbFrame->GetCanvas() )
                canvas->SetFocus();
        } );
    }

    if( m_runDragCommand )
    {
        PCB_SELECTION_TOOL* selTool = m_frame->GetToolManager()->GetTool<PCB_SELECTION_TOOL>();
        PCB_SELECTION&      selection = selTool->GetSelection();

        // Set the reference point to (0,0) where the new footprints were spread. This ensures
        // the move tool knows where the items are located, preventing an offset when the "warp
        // cursor to origin of moved object" preference is disabled.
        if( selection.Size() > 0 )
            selection.SetReferencePoint( VECTOR2I( 0, 0 ) );

        KIGFX::VIEW_CONTROLS* controls = m_frame->GetCanvas()->GetViewControls();
        controls->SetCursorPosition( controls->GetMousePosition() );
        m_frame->GetToolManager()->RunAction( PCB_ACTIONS::move );
    }
}


void DIALOG_UPDATE_PCB::PerformUpdate( bool aDryRun )
{
    m_messagePanel->Clear();

    REPORTER& reporter = m_messagePanel->Reporter();

    m_runDragCommand = false;

    m_netlist->SetFindByTimeStamp( !m_cbRelinkFootprints->GetValue() );
    m_netlist->SetReplaceFootprints( m_cbUpdateFootprints->GetValue() );

    if( !aDryRun )
    {
        m_frame->GetToolManager()->DeactivateTool();
        m_frame->GetToolManager()->RunAction( ACTIONS::selectionClear );
    }

    BOARD_NETLIST_UPDATER updater( m_frame, m_frame->GetBoard() );
    updater.SetReporter ( &reporter );
    updater.SetIsDryRun( aDryRun );
    updater.SetLookupByTimestamp( !m_cbRelinkFootprints->GetValue() );
    updater.SetDeleteUnusedFootprints( m_cbDeleteExtraFootprints->GetValue());
    updater.SetReplaceFootprints( m_cbUpdateFootprints->GetValue() );
    updater.SetTransferGroups( m_cbTransferGroups->GetValue() );
    updater.SetApplyDesignBlockLayouts( m_cbApplyDesignBlockLayouts->GetValue() );
    updater.SetOverrideLocks( m_cbOverrideLocks->GetValue() );
    updater.SetUpdateFields( m_cbUpdateFields->GetValue() );
    updater.SetRemoveExtraFields( m_cbRemoveExtraFields->GetValue() );
    updater.UpdateNetlist( *m_netlist );

    m_messagePanel->Flush( true );

    if( aDryRun )
        return;

    m_frame->OnNetlistChanged( updater, &m_runDragCommand );

    if( m_cbApplyDesignBlockLayouts->GetValue() )
    {
        TOOL_MANAGER*       toolMgr = m_frame->GetToolManager();
        PCB_SELECTION_TOOL* selTool = toolMgr->GetTool<PCB_SELECTION_TOOL>();

        for( PCB_GROUP* group : updater.GetAddedGroups() )
        {
            if( !group->HasDesignBlockLink() )
                continue;

            toolMgr->RunAction( ACTIONS::selectionClear );
            selTool->select( group );
            toolMgr->RunAction( PCB_ACTIONS::applyDesignBlockLayout );
        }

        toolMgr->RunAction( ACTIONS::selectionClear );
        m_runDragCommand = false;
    }
}


bool DIALOG_UPDATE_PCB::TransferDataToWindow()
{
    m_cbApplyDesignBlockLayouts->Enable( m_cbTransferGroups->GetValue() );

    PerformUpdate( true );

    return true;
}


void DIALOG_UPDATE_PCB::OnOptionChanged( wxCommandEvent& event )
{
    bool transferGroups = m_cbTransferGroups->GetValue();

    if( !transferGroups )
        m_cbApplyDesignBlockLayouts->SetValue( false );

    m_cbApplyDesignBlockLayouts->Enable( transferGroups );

    if( m_initialized )
    {
        PerformUpdate( true );
        m_sdbSizer1OK->Enable( true );
        m_sdbSizer1OK->SetDefault();
    }
}


void DIALOG_UPDATE_PCB::OnUpdateClick( wxCommandEvent& event )
{
    m_messagePanel->SetLabel( _( "Changes Applied to PCB" ) );
    PerformUpdate( false );

    s_appliedUpdateDialogs.insert( this );

    m_sdbSizer1Cancel->SetDefault();
    // wxWidgets has a tendency to keep both buttons highlighted without the following:
    m_sdbSizer1OK->Enable( false );

    // LantuEDA 优化：若本次更新无错误，自动关闭弹窗并跳转至 PCB 标签页；存在错误时保留窗口方便排查
    if( !hasUpdateErrors( m_messagePanel ) )
        closeUpdateDialogOk( this );
}
