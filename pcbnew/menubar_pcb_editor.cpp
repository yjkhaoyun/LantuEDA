/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2017 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright (C) 2012 SoftPLC Corporation, Dick Hollenbeck <dick@softplc.com>
 * Copyright (C) 2012 Wayne Stambaugh <stambaughw@verizon.net>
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

#include <advanced_config.h>
#include <autorouter/lantu_autorouter.h>
#include <tools/drawing_tool.h>
#include <bitmaps.h>
#include <file_history.h>
#include <kiface_base.h>
#include <layer_ids.h>
#include <pcb_edit_frame.h>
#include <pcbnew_id.h>
#include <pgm_base.h>
#include <settings/common_settings.h>
#include <tool/action_manager.h>
#include <tool/actions.h>
#include <pcb_draw_panel_gal.h>
#include <tool/tool_event.h>
#include <tool/tool_manager.h>
#include <tools/pcb_actions.h>
#include <tools/pcb_selection_tool.h>
#include <widgets/wx_menubar.h>

#include <unordered_map>
#include <unordered_set>


namespace
{

// 翻译几何约束子菜单中尚未被旧版 zh_CN.po 覆盖的英文词条，保留原有快捷键后缀
static void translateMenuItemLabel( wxMenuItem* aItem )
{
    if( !aItem )
        return;

    static const std::unordered_map<wxString, wxString> kConstraintMap = {
        { wxS( "Parallel" ),                     wxString::FromUTF8( "平行" ) },
        { wxS( "Perpendicular" ),                wxString::FromUTF8( "垂直" ) },
        { wxS( "Equal Length" ),                 wxString::FromUTF8( "等长" ) },
        { wxS( "Collinear" ),                    wxString::FromUTF8( "共线" ) },
        { wxS( "Angular Dimension" ),            wxString::FromUTF8( "角度约束" ) },
        { wxS( "Tangent" ),                      wxString::FromUTF8( "相切" ) },
        { wxS( "Horizontal" ),                   wxString::FromUTF8( "水平" ) },
        { wxS( "Vertical" ),                     wxString::FromUTF8( "竖直" ) },
        { wxS( "Fixed Length" ),                 wxString::FromUTF8( "固定长度" ) },
        { wxS( "Concentric" ),                   wxString::FromUTF8( "同心" ) },
        { wxS( "Equal Radius" ),                 wxString::FromUTF8( "等半径" ) },
        { wxS( "Fixed Radius" ),                 wxString::FromUTF8( "固定半径" ) },
        { wxS( "Arc Angle" ),                    wxString::FromUTF8( "圆弧角度" ) },
        { wxS( "Coincident..." ),                wxString::FromUTF8( "重合..." ) },
        { wxS( "Point on Line..." ),             wxString::FromUTF8( "点在线上..." ) },
        { wxS( "Midpoint..." ),                  wxString::FromUTF8( "中点..." ) },
        { wxS( "Symmetric..." ),                 wxString::FromUTF8( "对称..." ) },
        { wxS( "Fix in Place..." ),              wxString::FromUTF8( "固定位置..." ) },
        { wxS( "Remove Geometric Constraints" ), wxString::FromUTF8( "移除几何约束" ) },
    };

    wxString fullLabel = aItem->GetItemLabel();
    wxString textPart  = fullLabel.BeforeFirst( '\t' );
    wxString accelPart = fullLabel.AfterFirst( '\t' );
    wxString cleanText = wxMenuItem::GetLabelText( textPart );

    auto it = kConstraintMap.find( cleanText );
    if( it != kConstraintMap.end() )
    {
        wxString newLabel = it->second;
        if( !accelPart.IsEmpty() )
            newLabel += wxS( "\t" ) + accelPart;

        aItem->SetItemLabel( newLabel );
    }
}

} // namespace


void PCB_EDIT_FRAME::doReCreateMenuBar()
{
    PCB_SELECTION_TOOL* selTool = m_toolManager->GetTool<PCB_SELECTION_TOOL>();
    // wxWidgets handles the Mac Application menu behind the scenes, but that means
    // we always have to start from scratch with a new wxMenuBar.
    wxMenuBar*  oldMenuBar = GetMenuBar();
    WX_MENUBAR* menuBar    = new WX_MENUBAR();

    // Recreate all menus:

    //-- File menu -----------------------------------------------------------
    //
    ACTION_MENU*   fileMenu = new ACTION_MENU( false, selTool );
    static ACTION_MENU* openRecentMenu;

    if( Kiface().IsSingle() )   // not when under a project mgr
    {
        FILE_HISTORY& fileHistory = GetFileHistory();

        // Create the menu if it does not exist. Adding a file to/from the history
        // will automatically refresh the menu.
        if( !openRecentMenu )
        {
            openRecentMenu = new ACTION_MENU( false, selTool );
            openRecentMenu->SetIcon( BITMAPS::recent );

            fileHistory.UseMenu( openRecentMenu );
            fileHistory.AddFilesToMenu();
        }

        // Ensure the title is up to date after changing language
        openRecentMenu->SetTitle( _( "Open Recent" ) );
        fileHistory.UpdateClearText( openRecentMenu, _( "Clear Recent Files" ) );

        fileMenu->Add( ACTIONS::doNew );
        fileMenu->Add( ACTIONS::open );

        wxMenuItem* item = fileMenu->Add( openRecentMenu->Clone() );

        // Add the file menu condition here since it needs the item ID for the submenu
        ACTION_CONDITIONS cond;
        cond.Enable( FILE_HISTORY::FileHistoryNotEmpty( fileHistory ) );
        RegisterUIUpdateHandler( item->GetId(), cond );
    }

    fileMenu->Add( PCB_ACTIONS::appendBoard );
    fileMenu->Add( PCB_ACTIONS::compareBoardWithFile );

    wxMenuItem*       historyItem = fileMenu->Add( PCB_ACTIONS::compareBoardWithHistory );
    ACTION_CONDITIONS historyCond;
    historyCond.Enable(
            []( const SELECTION& )
            {
                COMMON_SETTINGS* cs = Pgm().GetCommonSettings();
                return cs && cs->AutosaveUsesLocalHistory();
            } );
    RegisterUIUpdateHandler( historyItem->GetId(), historyCond );

    fileMenu->AppendSeparator();

    fileMenu->Add( ACTIONS::save );

    // Save as menu:
    // under a project mgr we do not want to modify the board filename
    // to keep consistency with the project mgr which expects files names same as prj name
    // for main files
    if( Kiface().IsSingle() )
        fileMenu->Add( ACTIONS::saveAs );
    else
        fileMenu->Add( ACTIONS::saveCopy );

    fileMenu->Add( ACTIONS::revert );

    fileMenu->AppendSeparator();
    fileMenu->Add( PCB_ACTIONS::rescueAutosave );

    // Import submenu
    ACTION_MENU* submenuImport = new ACTION_MENU( false, selTool );
    submenuImport->SetTitle( _( "Import" ) );
    submenuImport->SetIcon( BITMAPS::import );

    submenuImport->Add( PCB_ACTIONS::importNetlist,          ACTION_MENU::NORMAL, _( "Netlist..." ) );
    submenuImport->Add( PCB_ACTIONS::importSpecctraSession,  ACTION_MENU::NORMAL, _( "Specctra Session..." ) );
    submenuImport->Add( PCB_ACTIONS::placeImportedGraphics,  ACTION_MENU::NORMAL, _( "Graphics..." ) );
    submenuImport->Add( PCB_ACTIONS::openNonKicadBoard );

    fileMenu->AppendSeparator();
    fileMenu->Add( submenuImport );

    // Export submenu
    ACTION_MENU* submenuExport = new ACTION_MENU( false, selTool );
    submenuExport->SetTitle( _( "Export" ) );
    submenuExport->SetIcon( BITMAPS::export_file );

    submenuExport->Add( PCB_ACTIONS::exportSpecctraDSN, ACTION_MENU::NORMAL, _( "Specctra DSN..." ) );
    submenuExport->Add( PCB_ACTIONS::exportGenCAD,      ACTION_MENU::NORMAL, _( "GenCAD..." ) );
    submenuExport->Add( PCB_ACTIONS::exportVRML,        ACTION_MENU::NORMAL, _( "VRML..." ) );
    submenuExport->Add( PCB_ACTIONS::exportIDF,         ACTION_MENU::NORMAL, _( "IDFv3..." ) );
    submenuExport->Add( PCB_ACTIONS::exportSTEP,        ACTION_MENU::NORMAL, _( "STEP/GLB/BREP/XAO/PLY/STL..." ) );
    submenuExport->Add( PCB_ACTIONS::exportCmpFile,     ACTION_MENU::NORMAL, _( "Footprint Association (.cmp) File..." ) );
    submenuExport->Add( PCB_ACTIONS::exportHyperlynx,   ACTION_MENU::NORMAL, _( "Hyperlynx..." ) );

    if( ADVANCED_CFG::GetCfg().m_ShowPcbnewExportNetlist && m_exportNetlistAction )
        submenuExport->Add( *m_exportNetlistAction );

    submenuExport->AppendSeparator();
    submenuExport->Add( PCB_ACTIONS::exportFootprints,  ACTION_MENU::NORMAL, _( "Footprints..." ) );

    fileMenu->Add( submenuExport );

    // Fabrication Outputs submenu
    ACTION_MENU* submenuFabOutputs = new ACTION_MENU( false, selTool );
    submenuFabOutputs->SetTitle( _( "Fabrication Outputs" ) );
    submenuFabOutputs->SetIcon( BITMAPS::fabrication );

    submenuFabOutputs->Add( PCB_ACTIONS::generateGerbers );
    submenuFabOutputs->Add( PCB_ACTIONS::generateDrillFiles );
    submenuFabOutputs->Add( PCB_ACTIONS::generateIPC2581File );
    submenuFabOutputs->Add( PCB_ACTIONS::generateODBPPFile );

    submenuFabOutputs->Add( PCB_ACTIONS::generatePosFile );
    submenuFabOutputs->Add( PCB_ACTIONS::generateReportFile );
    submenuFabOutputs->Add( PCB_ACTIONS::generateD356File );
    submenuFabOutputs->Add( PCB_ACTIONS::generateBOM );
    submenuFabOutputs->Add( PCB_ACTIONS::generateBOMLegacy );
    fileMenu->Add( submenuFabOutputs );

    fileMenu->AppendSeparator();
    fileMenu->Add( PCB_ACTIONS::boardSetup );

    fileMenu->AppendSeparator();
    fileMenu->Add( ACTIONS::pageSettings );
    fileMenu->Add( ACTIONS::print );
    fileMenu->Add( ACTIONS::plot );

    fileMenu->AppendSeparator();
    fileMenu->AddQuitOrClose( &Kiface(), _( "PCB Editor" ) );

    //-- Edit menu -----------------------------------------------------------
    //
    ACTION_MENU* editMenu = new ACTION_MENU( false, selTool );

    editMenu->Add( ACTIONS::undo );
    editMenu->Add( ACTIONS::redo );

    editMenu->AppendSeparator();
    editMenu->Add( ACTIONS::cut );
    editMenu->Add( ACTIONS::copy );
    editMenu->Add( ACTIONS::paste );
    editMenu->Add( ACTIONS::pasteSpecial );
    editMenu->Add( ACTIONS::doDelete );

    editMenu->AppendSeparator();

    // Select Submenu
    ACTION_MENU* selectSubMenu = new ACTION_MENU( false, selTool );
    selectSubMenu->SetTitle( _( "&Select" ) );

    selectSubMenu->Add( ACTIONS::selectAll );
    selectSubMenu->Add( ACTIONS::unselectAll );

    editMenu->Add( selectSubMenu );

    editMenu->AppendSeparator();
    editMenu->Add( ACTIONS::find );
    editMenu->Add( PCB_ACTIONS::findByProperties );

    editMenu->AppendSeparator();
    editMenu->Add( PCB_ACTIONS::extendGraphic );
    editMenu->Add( PCB_ACTIONS::trimGraphic );
    editMenu->Add( PCB_ACTIONS::editTracksAndVias );
    editMenu->Add( PCB_ACTIONS::editTextAndGraphics );
    editMenu->Add( PCB_ACTIONS::editTeardrops );
    editMenu->Add( PCB_ACTIONS::changeFootprints );
    editMenu->Add( PCB_ACTIONS::swapLayers );
    editMenu->Add( ACTIONS::gridOrigin );

    editMenu->AppendSeparator();
    editMenu->Add( PCB_ACTIONS::zoneFillAll );
    editMenu->Add( PCB_ACTIONS::zoneUnfillAll );
    editMenu->Add( PCB_ACTIONS::regenerateAllTuning );

    editMenu->AppendSeparator();
    editMenu->Add( ACTIONS::deleteTool );
    editMenu->Add( PCB_ACTIONS::globalDeletions );


    //----- View menu -----------------------------------------------------------
    //
    ACTION_MENU* viewMenu = new ACTION_MENU( false, selTool );

    ACTION_MENU* showHidePanels = new ACTION_MENU( false, selTool );
    showHidePanels->SetTitle( _( "Panels" ) );
    showHidePanels->Add( ACTIONS::showProperties,                 ACTION_MENU::CHECK );
    showHidePanels->Add( PCB_ACTIONS::showSearch,                 ACTION_MENU::CHECK );
    showHidePanels->Add( PCB_ACTIONS::showLayersManager,          ACTION_MENU::CHECK );
    showHidePanels->Add( PCB_ACTIONS::showNetInspector,           ACTION_MENU::CHECK );
    showHidePanels->Add( PCB_ACTIONS::showConstraintsPanel,       ACTION_MENU::CHECK );

    if( ADVANCED_CFG::GetCfg().m_EnablePcbDesignBlocks )
        showHidePanels->Add( PCB_ACTIONS::showDesignBlockPanel, ACTION_MENU::CHECK, _( "Design Blocks" ) );

    viewMenu->Add( showHidePanels );

    viewMenu->AppendSeparator();
    viewMenu->Add( ACTIONS::showFootprintBrowser );
    viewMenu->Add( ACTIONS::show3DViewer );

    viewMenu->AppendSeparator();
    viewMenu->Add( ACTIONS::zoomInCenter );
    viewMenu->Add( ACTIONS::zoomOutCenter );
    viewMenu->Add( ACTIONS::zoomFitScreen );
    viewMenu->Add( ACTIONS::zoomFitObjects );
    viewMenu->Add( ACTIONS::zoomFitSelection );
    viewMenu->Add( ACTIONS::zoomTool );
    viewMenu->Add( ACTIONS::zoomRedraw );

    viewMenu->AppendSeparator();
    // Drawing Mode Submenu
    ACTION_MENU* drawingModeSubMenu = new ACTION_MENU( false, selTool );
    drawingModeSubMenu->SetTitle( _( "&Drawing Mode" ) );
    drawingModeSubMenu->SetIcon( BITMAPS::add_zone );

    drawingModeSubMenu->Add( PCB_ACTIONS::zoneDisplayFilled,   ACTION_MENU::CHECK );
    drawingModeSubMenu->Add( PCB_ACTIONS::zoneDisplayOutline,  ACTION_MENU::CHECK );

    if( ADVANCED_CFG::GetCfg().m_ExtraZoneDisplayModes )
    {
        drawingModeSubMenu->Add( PCB_ACTIONS::zoneDisplayFractured,    ACTION_MENU::CHECK );
        drawingModeSubMenu->Add( PCB_ACTIONS::zoneDisplayTriangulated, ACTION_MENU::CHECK );
    }

    drawingModeSubMenu->AppendSeparator();
    drawingModeSubMenu->Add( PCB_ACTIONS::padDisplayMode,      ACTION_MENU::CHECK );
    drawingModeSubMenu->Add( PCB_ACTIONS::viaDisplayMode,      ACTION_MENU::CHECK );
    drawingModeSubMenu->Add( PCB_ACTIONS::trackDisplayMode,    ACTION_MENU::CHECK );

    drawingModeSubMenu->AppendSeparator();
    drawingModeSubMenu->Add( PCB_ACTIONS::graphicsOutlines,    ACTION_MENU::CHECK );
    drawingModeSubMenu->Add( PCB_ACTIONS::textOutlines,        ACTION_MENU::CHECK );

    viewMenu->Add( drawingModeSubMenu );

    // Contrast Mode Submenu
    ACTION_MENU* contrastModeSubMenu = new ACTION_MENU( false, selTool );
    contrastModeSubMenu->SetTitle( _( "&Contrast Mode" ) );
    contrastModeSubMenu->SetIcon( BITMAPS::contrast_mode );

    contrastModeSubMenu->Add( ACTIONS::highContrastMode,    ACTION_MENU::CHECK );
    contrastModeSubMenu->Add( PCB_ACTIONS::layerAlphaDec );
    contrastModeSubMenu->Add( PCB_ACTIONS::layerAlphaInc );
    viewMenu->Add( contrastModeSubMenu );

    viewMenu->Add( PCB_ACTIONS::flipBoard,                  ACTION_MENU::CHECK );

#ifdef __APPLE__
    viewMenu->AppendSeparator();
#endif

    //-- Place Menu ----------------------------------------------------------
    //
    ACTION_MENU* placeMenu = new ACTION_MENU( false, selTool );

    // LantuEDA 一键放置板框入口（点击自动切换到边框层 Edge.Cuts 再绘图，对标嘉立创专业版）
    constexpr int ID_LANTU_AUTO_ROUTE        = 26950;
    constexpr int ID_LANTU_PLACE_OUTLINE_RECT = 26951;
    constexpr int ID_LANTU_PLACE_OUTLINE_POLY = 26952;
    constexpr int ID_LANTU_ONE_CLICK_POUR     = 26953;
    constexpr int ID_LANTU_PLACE_ZONE_RECT    = 26954;

    placeMenu->Append( ID_LANTU_PLACE_OUTLINE_RECT,
                       wxString::FromUTF8( "放置板框 (矩形)" ),
                       wxString::FromUTF8( "自动切换到边框层 (Edge.Cuts) 并绘制闭合矩形电路板外框" ) );
    placeMenu->Append( ID_LANTU_PLACE_OUTLINE_POLY,
                       wxString::FromUTF8( "放置板框 (多边形)" ),
                       wxString::FromUTF8( "自动切换到边框层 (Edge.Cuts) 并绘制异形多边形电路板外框" ) );
    placeMenu->AppendSeparator();

    placeMenu->Add( PCB_ACTIONS::placeFootprint );
    placeMenu->Add( PCB_ACTIONS::drawVia );
    placeMenu->Add( PCB_ACTIONS::placeViaStack, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "放置微孔叠层" ) );
    placeMenu->Add( PCB_ACTIONS::makeViaStack, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "从选中项创建微孔叠层" ) );
    placeMenu->Append( ID_LANTU_ONE_CLICK_POUR,
                       wxString::FromUTF8( "一键铺铜 (按板框)..." ),
                       wxString::FromUTF8( "自动读取板框 (Edge.Cuts) 轮廓，一键配置网络与铜层并立即填充" ) );
    placeMenu->Append( ID_LANTU_PLACE_ZONE_RECT,
                       wxString::FromUTF8( "铺铜区域 (矩形)" ),
                       wxString::FromUTF8( "嘉立创风格两点拉框绘制矩形铺铜，完成后自动填充" ) );
    placeMenu->Add( PCB_ACTIONS::drawZone, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "铺铜区域 (多边形)" ) );
    placeMenu->Add( PCB_ACTIONS::drawCopperThievingZone, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "平衡铺铜区 (盗铜)" ) );
    placeMenu->Add( PCB_ACTIONS::drawRuleArea, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "禁止区 / 规则区域" ) );

    ACTION_MENU* muwaveSubmenu = new ACTION_MENU( false, selTool );
    muwaveSubmenu->SetTitle( _( "Draw Microwave Shapes" ) );
    muwaveSubmenu->SetIcon( BITMAPS::mw_add_line );
    muwaveSubmenu->Add( PCB_ACTIONS::microwaveCreateLine );
    muwaveSubmenu->Add( PCB_ACTIONS::microwaveCreateGap );
    muwaveSubmenu->Add( PCB_ACTIONS::microwaveCreateStub );
    muwaveSubmenu->Add( PCB_ACTIONS::microwaveCreateStubArc );
    muwaveSubmenu->Add( PCB_ACTIONS::microwaveCreateFunctionShape );
    placeMenu->Add( muwaveSubmenu );

    placeMenu->AppendSeparator();
    placeMenu->Add( PCB_ACTIONS::drawLine );
    placeMenu->Add( PCB_ACTIONS::drawArc );
    placeMenu->Add( PCB_ACTIONS::drawRectangle );
    placeMenu->Add( PCB_ACTIONS::drawCircle );
    placeMenu->Add( PCB_ACTIONS::drawEllipse );
    placeMenu->Add( PCB_ACTIONS::drawEllipseArc );
    placeMenu->Add( PCB_ACTIONS::drawPolygon );
    placeMenu->Add( PCB_ACTIONS::drawBezier );
    placeMenu->Add( PCB_ACTIONS::placeReferenceImage );
    placeMenu->Add( PCB_ACTIONS::placeText );
    placeMenu->Add( PCB_ACTIONS::drawTextBox );
    placeMenu->Add( PCB_ACTIONS::drawTable );
    placeMenu->Add( PCB_ACTIONS::placePoint );
    placeMenu->Add( PCB_ACTIONS::placeBarcode );

    placeMenu->AppendSeparator();
    ACTION_MENU* dimensionSubmenu = new ACTION_MENU( false, selTool );
    dimensionSubmenu->SetTitle( _( "Draw Dimensions" ) );
    dimensionSubmenu->SetIcon( BITMAPS::add_aligned_dimension );
    dimensionSubmenu->Add( PCB_ACTIONS::drawOrthogonalDimension );
    dimensionSubmenu->Add( PCB_ACTIONS::drawAlignedDimension );
    dimensionSubmenu->Add( PCB_ACTIONS::drawCenterDimension );
    dimensionSubmenu->Add( PCB_ACTIONS::drawRadialDimension );
    dimensionSubmenu->Add( PCB_ACTIONS::drawLeader );
    placeMenu->Add( dimensionSubmenu );

    // 几何约束子菜单（中文化）
    ACTION_MENU* constraintsSubmenu = new ACTION_MENU( false, selTool );
    constraintsSubmenu->SetTitle( wxString::FromUTF8( "几何约束" ) );
    constraintsSubmenu->SetIcon( BITMAPS::measurement );

    for( const TOOL_ACTION* action : PCB_ACTIONS::ConstraintAddActions() )
        translateMenuItemLabel( constraintsSubmenu->Add( *action ) );

    constraintsSubmenu->AppendSeparator();
    translateMenuItemLabel( constraintsSubmenu->Add( PCB_ACTIONS::removeConstraints ) );
    placeMenu->Add( constraintsSubmenu );

    placeMenu->AppendSeparator();
    placeMenu->Add( PCB_ACTIONS::placeCharacteristics );
    placeMenu->Add( PCB_ACTIONS::placeStackup );
    placeMenu->Add( PCB_ACTIONS::placeDrillChart, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "添加钻孔表" ) );
    placeMenu->Add( PCB_ACTIONS::placeDrillMap, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "添加钻孔分布图" ) );

    placeMenu->AppendSeparator();
    placeMenu->Add( PCB_ACTIONS::drillOrigin );
    placeMenu->Add( PCB_ACTIONS::drillResetOrigin );
    placeMenu->Add( ACTIONS::gridSetOrigin );
    placeMenu->Add( ACTIONS::gridResetOrigin );
    placeMenu->AppendSeparator();
    placeMenu->Add( PCB_ACTIONS::placeGridItem, ACTION_MENU::NORMAL,
                    wxString::FromUTF8( "放置网格项" ) );
    placeMenu->AppendSeparator();
    ACTION_MENU* autoplaceSubmenu = new ACTION_MENU( false, selTool );
    autoplaceSubmenu->SetTitle( _( "Auto-Place Footprints" ) );
    autoplaceSubmenu->SetIcon( BITMAPS::mode_module );

    autoplaceSubmenu->Add( PCB_ACTIONS::autoplaceOffboardComponents );
    autoplaceSubmenu->Add( PCB_ACTIONS::autoplaceSelectedComponents );

    placeMenu->Add( autoplaceSubmenu );

    auto startOutlineDraw = [this]( const TOOL_ACTION* aAction )
    {
        CallAfter( [this, aAction]()
        {
            if( m_toolManager )
                m_toolManager->DeactivateTool();

            SetActiveLayer( Edge_Cuts );

            if( m_toolManager && aAction )
            {
                TOOL_EVENT evt = aAction->MakeEvent();
                evt.SetHasPosition( false );
                m_toolManager->ProcessEvent( evt );
            }

            if( GetCanvas() )
                GetCanvas()->SetFocus();
        } );
    };

    placeMenu->Bind( wxEVT_MENU,
                     [startOutlineDraw]( wxCommandEvent& ) { startOutlineDraw( &PCB_ACTIONS::drawRectangle ); },
                     ID_LANTU_PLACE_OUTLINE_RECT );

    auto startRectZoneDraw = [this]()
    {
        CallAfter( [this]()
        {
            if( m_toolManager )
            {
                m_toolManager->DeactivateTool();

                if( DRAWING_TOOL* drawTool = m_toolManager->GetTool<DRAWING_TOOL>() )
                    drawTool->SetNextZoneRectangular( true );

                TOOL_EVENT evt = PCB_ACTIONS::drawZone.MakeEvent();
                evt.SetHasPosition( false );
                m_toolManager->ProcessEvent( evt );
            }

            if( GetCanvas() )
                GetCanvas()->SetFocus();
        } );
    };

    placeMenu->Bind( wxEVT_MENU,
                     [startOutlineDraw]( wxCommandEvent& ) { startOutlineDraw( &PCB_ACTIONS::drawPolygon ); },
                     ID_LANTU_PLACE_OUTLINE_POLY );

    placeMenu->Bind( wxEVT_MENU,
                     [this]( wxCommandEvent& )
                     {
                         CallAfter( [this]() { DRAWING_TOOL::RunOneClickCopperPour( this ); } );
                     },
                     ID_LANTU_ONE_CLICK_POUR );

    placeMenu->Bind( wxEVT_MENU,
                     [startRectZoneDraw]( wxCommandEvent& ) { startRectZoneDraw(); },
                     ID_LANTU_PLACE_ZONE_RECT );

    //-- Route Menu ----------------------------------------------------------
    //
    ACTION_MENU* routeMenu = new ACTION_MENU( false, selTool );

    routeMenu->Add( PCB_ACTIONS::selectLayerPair );

    routeMenu->AppendSeparator();
    routeMenu->Add( PCB_ACTIONS::routeSingleTrack );
    routeMenu->Add( PCB_ACTIONS::routeDiffPair );

    routeMenu->AppendSeparator();
    routeMenu->Add( PCB_ACTIONS::tuneSingleTrack );
    routeMenu->Add( PCB_ACTIONS::tuneDiffPair );
    routeMenu->Add( PCB_ACTIONS::tuneSkew );

    // LantuEDA 一键自动布线入口（ID 必须小于 32767，避免 Win32 WM_COMMAND 有符号 16 位溢出）
    routeMenu->AppendSeparator();
    routeMenu->Append( ID_LANTU_AUTO_ROUTE,
                       wxString::FromUTF8( "一键自动布线...\tCtrl+Shift+R" ),
                       wxString::FromUTF8( "配置布线规则与忽略网络，内置 Freerouting 渐进式自动布线" ) );

    routeMenu->Bind( wxEVT_MENU,
                     [this]( wxCommandEvent& )
                     {
                         CallAfter( [this]() { LantuAutorouter::ShowDialog( this ); } );
                     },
                     ID_LANTU_AUTO_ROUTE );

    static std::unordered_set<const PCB_EDIT_FRAME*> s_lantuMenuBoundFrames;

    if( s_lantuMenuBoundFrames.insert( this ).second )
    {
        Bind( wxEVT_MENU,
              [this]( wxCommandEvent& )
              {
                  CallAfter( [this]() { LantuAutorouter::ShowDialog( this ); } );
              },
              ID_LANTU_AUTO_ROUTE );

        Bind( wxEVT_MENU,
              [startOutlineDraw]( wxCommandEvent& ) { startOutlineDraw( &PCB_ACTIONS::drawRectangle ); },
              ID_LANTU_PLACE_OUTLINE_RECT );

        Bind( wxEVT_MENU,
              [startOutlineDraw]( wxCommandEvent& ) { startOutlineDraw( &PCB_ACTIONS::drawPolygon ); },
              ID_LANTU_PLACE_OUTLINE_POLY );

        Bind( wxEVT_MENU,
              [this]( wxCommandEvent& )
              {
                  CallAfter( [this]() { DRAWING_TOOL::RunOneClickCopperPour( this ); } );
              },
              ID_LANTU_ONE_CLICK_POUR );

        Bind( wxEVT_MENU,
              [startRectZoneDraw]( wxCommandEvent& ) { startRectZoneDraw(); },
              ID_LANTU_PLACE_ZONE_RECT );

        Bind( wxEVT_DESTROY,
              [this]( wxWindowDestroyEvent& aEvt )
              {
                  if( aEvt.GetEventObject() == this )
                      s_lantuMenuBoundFrames.erase( this );

                  aEvt.Skip();
              } );
    }

    routeMenu->AppendSeparator();
    routeMenu->Add( PCB_ACTIONS::routerSettingsDialog );


    //-- Inspect Menu --------------------------------------------------------
    //
    ACTION_MENU* inspectMenu = new ACTION_MENU( false, selTool );

    inspectMenu->Add( PCB_ACTIONS::boardStatistics );
    inspectMenu->Add( ACTIONS::measureTool );

    inspectMenu->AppendSeparator();
    inspectMenu->Add( PCB_ACTIONS::runDRC );
    inspectMenu->Add( ACTIONS::prevMarker );
    inspectMenu->Add( ACTIONS::nextMarker );
    inspectMenu->Add( ACTIONS::excludeMarker );

    inspectMenu->AppendSeparator();
    inspectMenu->Add( PCB_ACTIONS::inspectClearance );
    inspectMenu->Add( PCB_ACTIONS::inspectConstraints );
    inspectMenu->Add( PCB_ACTIONS::showFootprintAssociations );
    inspectMenu->Add( PCB_ACTIONS::diffFootprint );


    //-- Tools menu ----------------------------------------------------------
    //
    ACTION_MENU* toolsMenu = new ACTION_MENU( false, selTool );

    toolsMenu->Add( ACTIONS::updatePcbFromSchematic )->Enable( !Kiface().IsSingle() );
    toolsMenu->Add( PCB_ACTIONS::showEeschema );

    if( !Kiface().IsSingle() )
        toolsMenu->Add( ACTIONS::showProjectManager );

    toolsMenu->Add( ACTIONS::showCalculatorTools );

    toolsMenu->AppendSeparator();
    toolsMenu->Add( PCB_ACTIONS::drcRuleEditor );
    toolsMenu->Add( PCB_ACTIONS::showDrillGroups );

    toolsMenu->AppendSeparator();
    toolsMenu->Add( ACTIONS::showFootprintEditor );
    toolsMenu->Add( PCB_ACTIONS::updateFootprints );
    toolsMenu->Add( PCB_ACTIONS::migrate3DModels );
    toolsMenu->Add( PCB_ACTIONS::editFootprintFields );

    //Zones management
    toolsMenu->AppendSeparator();
    toolsMenu->Add( PCB_ACTIONS::zonesManager );

    if( ADVANCED_CFG::GetCfg().m_EnableGenerators )
    {
        toolsMenu->AppendSeparator();
        toolsMenu->Add( PCB_ACTIONS::generatorsShowManager );
        toolsMenu->Add( PCB_ACTIONS::regenerateAll );
        toolsMenu->Add( PCB_ACTIONS::regenerateSelected );
    }

    toolsMenu->AppendSeparator();
    toolsMenu->Add( PCB_ACTIONS::cleanupTracksAndVias );
    toolsMenu->Add( PCB_ACTIONS::removeUnusedPads );
    toolsMenu->Add( PCB_ACTIONS::cleanupGraphics );
    toolsMenu->Add( PCB_ACTIONS::repairBoard );

    toolsMenu->AppendSeparator();
    toolsMenu->Add( PCB_ACTIONS::collect3DModels );

    toolsMenu->AppendSeparator();
    toolsMenu->Add( PCB_ACTIONS::boardReannotate );
    toolsMenu->Add( ACTIONS::updateSchematicFromPcb )->Enable( !Kiface().IsSingle() );

    ACTION_MENU* multichannelSubmenu = new ACTION_MENU( false, selTool );
    multichannelSubmenu->SetTitle( _( "Multi-Channel" ) );
    multichannelSubmenu->SetIcon( BITMAPS::mode_module );
    multichannelSubmenu->Add( PCB_ACTIONS::generatePlacementRuleAreas );
    multichannelSubmenu->Add( PCB_ACTIONS::repeatLayout );

    toolsMenu->Add( multichannelSubmenu );

    ACTION_MENU* submenuActionPlugins = new ACTION_MENU( false, selTool );
    submenuActionPlugins->SetTitle( _( "External Plugins" ) );
    submenuActionPlugins->SetIcon( BITMAPS::puzzle_piece );

    submenuActionPlugins->Add( ACTIONS::pluginsReload );
    submenuActionPlugins->Add( PCB_ACTIONS::pluginsShowFolder );

    toolsMenu->AppendSeparator();
    toolsMenu->Add( submenuActionPlugins );

    //-- Preferences menu ----------------------------------------------------
    //
    ACTION_MENU* prefsMenu = new ACTION_MENU( false, selTool );

    prefsMenu->Add( ACTIONS::configurePaths );
    prefsMenu->Add( ACTIONS::showFootprintLibTable );

    if( ADVANCED_CFG::GetCfg().m_EnablePcbDesignBlocks )
        prefsMenu->Add( ACTIONS::showDesignBlockLibTable );

    prefsMenu->Add( ACTIONS::openPreferences );

    prefsMenu->AppendSeparator();
    AddMenuLanguageList( prefsMenu, selTool );


    //--MenuBar -----------------------------------------------------------
    //
    menuBar->Append( fileMenu,    _( "&File" ) );
    menuBar->Append( editMenu,    _( "&Edit" ) );
    menuBar->Append( viewMenu,    _( "&View" ) );
    menuBar->Append( placeMenu,   _( "&Place" ) );
    menuBar->Append( routeMenu,   _( "Ro&ute" ) );
    menuBar->Append( inspectMenu, _( "&Inspect" ) );
    menuBar->Append( toolsMenu,   _( "&Tools" ) );
    menuBar->Append( prefsMenu,   _( "P&references" ) );
    AddStandardHelpMenu( menuBar );

    SetMenuBar( menuBar );
    delete oldMenuBar;

}