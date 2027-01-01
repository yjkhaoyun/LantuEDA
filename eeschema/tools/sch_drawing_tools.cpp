/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2019-2023 CERN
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

#include "sch_sheet_path.h"
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <kiplatform/ui.h>
#include <optional>
#include <project_sch.h>
#include <tools/sch_drawing_tools.h>
#include <tools/sch_line_wire_bus_tool.h>
#include <tools/sch_selection_tool.h>
#include <tools/ee_grid_helper.h>
#include <tool/arc_draw_behavior.h>
#include <tools/rule_area_create_helper.h>
#include <gal/graphics_abstraction_layer.h>
#include <sch_actions.h>
#include <sch_tool_utils.h>
#include <sch_edit_frame.h>
#include <widgets/wx_infobar.h>
#include <pgm_base.h>
#include <design_block.h>
#include <widgets/sch_design_block_pane.h>
#include <eeschema_id.h>
#include <confirm.h>
#include <view/view_controls.h>
#include <view/view.h>
#include <sch_symbol.h>
#include <sch_pin.h> // 🌟 新增：用于识别引脚末端及读取引脚名称
#include <sch_no_connect.h>
#include <sch_group.h>
#include <sch_line.h>
#include <sch_junction.h>
#include <sch_bus_entry.h>
#include <sch_table.h>
#include <sch_tablecell.h>
#include <sch_sheet.h>
#include <sch_sheet_pin.h>
#include <sch_label.h>
#include <sch_bitmap.h>
#include <schematic.h>
#include <sch_commit.h>
#include <scoped_set_reset.h>
#include <libraries/legacy_symbol_library.h>
#include <eeschema_settings.h>
#include <dialogs/dialog_label_properties.h>
#include <dialogs/dialog_text_properties.h>
#include <dialogs/dialog_wire_bus_properties.h>
#include <dialogs/dialog_junction_props.h>
#include <dialogs/dialog_table_properties.h>
#include <import_gfx/dialog_import_gfx_sch.h>
#include <sync_sheet_pin/sheet_synchronization_agent.h>
#include <string_utils.h>
#include <wildcards_and_files_ext.h>
#include <wx/ffile.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/msgdlg.h>
#include <wx/utils.h>

// 引入 WebView 和 JSON 解析器 (蓝兔智营专属)
#include <wx/webview.h>
#include <nlohmann/json.hpp>

#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#endif

using SCOPED_DRAW_MODE = SCOPED_SET_RESET<SCH_DRAWING_TOOLS::MODE>;

namespace
{

constexpr int kLantuDetailPlaceEventId = 29873;

struct LANTU_DIRECT_PLACE_REQ
{
    wxString libId;
    wxString symbolUrl;
    wxString fpUrl;
    wxString fpName;
};

static std::unordered_map<wxWindow*, LANTU_DIRECT_PLACE_REQ>& getPendingDirectPlaceMap()
{
    static auto* s_map = new std::unordered_map<wxWindow*, LANTU_DIRECT_PLACE_REQ>();
    return *s_map;
}

static std::unordered_set<wxWindow*>& getBoundDetailPlaceFrames()
{
    static auto* s_set = new std::unordered_set<wxWindow*>();
    return *s_set;
}

static bool parseLantuPlaceSymbolPayload( const wxString& aRawMsg, LANTU_DIRECT_PLACE_REQ& aOutReq )
{
    wxString msg = aRawMsg;

    if( msg.StartsWith( wxS( "\"" ) ) && msg.EndsWith( wxS( "\"" ) ) )
    {
        msg = msg.Mid( 1, msg.Length() - 2 );
        msg.Replace( wxS( "\\\"" ), wxS( "\"" ) );
    }

    try
    {
        auto j = nlohmann::json::parse( msg.ToStdString() );

        if( j.is_string() )
            j = nlohmann::json::parse( j.get<std::string>() );

        if( j.contains( "type" ) && j["type"] == "LantuEdaBridge" && j.contains( "body" ) )
            j = nlohmann::json::parse( j["body"].get<std::string>() );

        if( !j.contains( "action" ) || j["action"] != "place_symbol" )
            return false;

        if( j.contains( "lib_id" ) && j["lib_id"].is_string() )
            aOutReq.libId = wxString::FromUTF8( j["lib_id"].get<std::string>() );
        if( j.contains( "sym_url" ) && j["sym_url"].is_string() )
            aOutReq.symbolUrl = wxString::FromUTF8( j["sym_url"].get<std::string>() );
        if( j.contains( "fp_url" ) && j["fp_url"].is_string() )
            aOutReq.fpUrl = wxString::FromUTF8( j["fp_url"].get<std::string>() );
        if( j.contains( "fp_name" ) && j["fp_name"].is_string() )
            aOutReq.fpName = wxString::FromUTF8( j["fp_name"].get<std::string>() );

        return !aOutReq.libId.IsEmpty() && !aOutReq.symbolUrl.IsEmpty();
    }
    catch( ... )
    {
        return false;
    }
}

static bool hasPendingDirectPlace( wxWindow* aFrame )
{
    auto& m = getPendingDirectPlaceMap();
    return aFrame && m.find( aFrame ) != m.end();
}

static bool takePendingDirectPlace( wxWindow* aFrame, LANTU_DIRECT_PLACE_REQ& aOutReq )
{
    auto& m  = getPendingDirectPlaceMap();
    auto  it = m.find( aFrame );

    if( it == m.end() )
        return false;

    aOutReq = std::move( it->second );
    m.erase( it );
    return true;
}

// 🌟 蓝兔智营：仅修正原理图符号(LIB_SYMBOL)局部原点偏移，完全不触碰 PCB 封装与贴片坐标
static void recenterLantuLibSymbol( LIB_SYMBOL& aSymbol )
{
    int minX = std::numeric_limits<int>::max();
    int maxX = std::numeric_limits<int>::min();
    int minY = std::numeric_limits<int>::max();
    int maxY = std::numeric_limits<int>::min();

    bool     hasBody = false;
    bool     hasPin  = false;
    VECTOR2I refPinPos( 0, 0 );

    // 1. 仅统计引脚与本体图形的包围盒（跳过注入在 (0,0) 的属性字段，防止被隐藏字段拉偏）
    for( const SCH_ITEM& item : aSymbol.GetDrawItems() )
    {
        if( item.Type() == SCH_FIELD_T )
            continue;

        if( !hasPin && item.Type() == SCH_PIN_T )
        {
            refPinPos = item.GetPosition();
            hasPin    = true;
        }

        const BOX2I bbox = item.GetBoundingBox();
        const int   bx0  = std::min( bbox.GetLeft(), bbox.GetRight() );
        const int   bx1  = std::max( bbox.GetLeft(), bbox.GetRight() );
        const int   by0  = std::min( bbox.GetTop(), bbox.GetBottom() );
        const int   by1  = std::max( bbox.GetTop(), bbox.GetBottom() );

        minX    = std::min( minX, bx0 );
        maxX    = std::max( maxX, bx1 );
        minY    = std::min( minY, by0 );
        maxY    = std::max( maxY, by1 );
        hasBody = true;
    }

    if( !hasBody )
        return;

    const int  cx                = minX + ( maxX - minX ) / 2;
    const int  cy                = minY + ( maxY - minY ) / 2;
    const int  threshold         = schIUScale.MilsToIU( 150 ); // 仅原点脱离本体或偏心超过 150 mils (3.81mm) 时校准
    const bool originOutsideBody = ( 0 < minX || 0 > maxX || 0 < minY || 0 > maxY );

    if( !originOutsideBody && std::abs( cx ) <= threshold && std::abs( cy ) <= threshold )
        return;

    // 2. 计算平移量，并以首引脚为基准吸附到 50 mil (1.27mm) 标准原理图栅格，确保引脚不脱格
    const int gridStep = schIUScale.MilsToIU( 50 );
    VECTOR2I  delta( 0, 0 );

    if( hasPin )
    {
        VECTOR2I idealPinPos( refPinPos.x - cx, refPinPos.y - cy );
        VECTOR2I snappedPinPos(
                KiROUND( static_cast<double>( idealPinPos.x ) / gridStep ) * gridStep,
                KiROUND( static_cast<double>( idealPinPos.y ) / gridStep ) * gridStep );
        delta = snappedPinPos - refPinPos;
    }
    else
    {
        delta = VECTOR2I(
                KiROUND( static_cast<double>( -cx ) / gridStep ) * gridStep,
                KiROUND( static_cast<double>( -cy ) / gridStep ) * gridStep );
    }

    if( delta == VECTOR2I( 0, 0 ) )
        return;

    // 3. 整体平移本体与引脚；隐藏字段直接归零在 (0,0)，防止把符号包围盒再次撑大
    const int fieldMargin = schIUScale.MilsToIU( 300 );

    for( SCH_ITEM& item : aSymbol.GetDrawItems() )
    {
        if( item.Type() == SCH_FIELD_T )
        {
            SCH_FIELD& field = static_cast<SCH_FIELD&>( item );

            if( !field.IsVisible() )
            {
                field.SetPosition( VECTOR2I( 0, 0 ) );
            }
            else
            {
                VECTOR2I fp       = field.GetPosition();
                bool     nearBody = ( fp.x >= minX - fieldMargin && fp.x <= maxX + fieldMargin
                                      && fp.y >= minY - fieldMargin && fp.y <= maxY + fieldMargin );
                if( nearBody )
                    field.Move( delta );
                else
                    field.SetPosition( VECTOR2I( 0, 0 ) );
            }
        }
        else
        {
            item.Move( delta );
        }
    }

    auto clearCache = []( auto& aSym )
    {
        if constexpr( requires { aSym.ClearBoundingBoxCache(); } )
            aSym.ClearBoundingBoxCache();
    };
    clearCache( aSymbol );
}

// 🌟 蓝兔智营：对阿里云 OSS 下载链接的路径部分做 RFC 3986 百分号编码（保留已编码的 %XX 不重复转义）
// 解决阿里云 OSS 将路径中裸 '+' 解析为空格、'#' 被当作锚点截断以及空格/中文/特殊符号导致 curl 22 (404) 的问题
static wxString encodeLantuOssUrlPath( const wxString& aRawUrl )
{
    wxString trimmed = aRawUrl;
    trimmed.Trim( true ).Trim( false );
    trimmed.Replace( wxS( "\"" ), wxS( "" ) );

    const wxScopedCharBuffer utf8Buf = trimmed.ToUTF8();
    if( !utf8Buf )
        return trimmed;

    const std::string raw( utf8Buf.data(), utf8Buf.length() );

    const size_t queryPos  = raw.find( '?' );
    const size_t pathEnd   = ( queryPos == std::string::npos ) ? raw.size() : queryPos;
    const size_t schemePos = raw.find( "://" );
    size_t       pathStart = 0;

    if( schemePos != std::string::npos && schemePos + 3 < pathEnd )
    {
        const size_t firstSlash = raw.find( '/', schemePos + 3 );
        if( firstSlash == std::string::npos || firstSlash >= pathEnd )
            return trimmed;

        pathStart = firstSlash;
    }

    auto isHexDigit = []( unsigned char c ) -> bool
    {
        return ( c >= '0' && c <= '9' ) || ( c >= 'A' && c <= 'F' ) || ( c >= 'a' && c <= 'f' );
    };

    auto isUnreservedOrSlash = []( unsigned char c ) -> bool
    {
        return ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) || ( c >= '0' && c <= '9' )
               || c == '-' || c == '_' || c == '.' || c == '~' || c == '/';
    };

    static constexpr char kHex[] = "0123456789ABCDEF";

    std::string out;
    out.reserve( raw.size() + 32 );
    out.append( raw, 0, pathStart );

    for( size_t i = pathStart; i < pathEnd; ++i )
    {
        const unsigned char c = static_cast<unsigned char>( raw[i] );

        if( isUnreservedOrSlash( c ) )
        {
            out.push_back( static_cast<char>( c ) );
        }
        else if( c == '%' && i + 2 < pathEnd
                 && isHexDigit( static_cast<unsigned char>( raw[i + 1] ) )
                 && isHexDigit( static_cast<unsigned char>( raw[i + 2] ) ) )
        {
            out.push_back( '%' );
            out.push_back( raw[i + 1] );
            out.push_back( raw[i + 2] );
            i += 2;
        }
        else
        {
            out.push_back( '%' );
            out.push_back( kHex[( c >> 4 ) & 0x0F] );
            out.push_back( kHex[c & 0x0F] );
        }
    }

    if( queryPos != std::string::npos )
        out.append( raw, queryPos, std::string::npos );

    return wxString::FromUTF8( out.data(), out.size() );
}

// 校验下载的临时文件是否为有效的 KiCad 原理图符号文件，避免把代理/网关返回的 HTML/XML 报错页当成模型
static bool isValidLantuSymbolFile( const wxString& aFilePath )
{
    if( !wxFileExists( aFilePath ) )
        return false;

    const wxULongLong fsize = wxFileName::GetSize( aFilePath );
    if( fsize == wxInvalidSize || fsize == 0 )
        return false;

    wxFFile file( aFilePath, wxS( "rb" ) );
    if( !file.IsOpened() )
        return false;

    char   buf[1024];
    size_t nread = file.Read( buf, sizeof( buf ) );
    if( nread == 0 )
        return false;

    std::string head( buf, nread );
    return head.find( "(kicad_symbol_lib" ) != std::string::npos
           || head.find( "(symbol" ) != std::string::npos;
}

#ifdef __WXMSW__
// 🌟 Windows 原生 WinINet 下载通道（动态加载 urlmon.dll / wininet.dll，无需修改 CMakeLists）
// 复用系统浏览器同款 TLS 证书与代理栈，彻底规避命令行 curl.exe 触发错误码 35 (SSL_CONNECT_ERROR)
static bool downloadLantuFileWinInet( const wxString& aUrl, const wxString& aDestPath, wxString& aErrOut )
{
    if( wxFileExists( aDestPath ) )
        wxRemoveFile( aDestPath );

    if( HMODULE hWinInet = ::LoadLibraryW( L"wininet.dll" ) )
    {
        using FnDeleteUrlCacheEntryW = BOOL( WINAPI* )( LPCWSTR );
        if( auto fnDeleteCache = reinterpret_cast<FnDeleteUrlCacheEntryW>(
                    ::GetProcAddress( hWinInet, "DeleteUrlCacheEntryW" ) ) )
        {
            fnDeleteCache( aUrl.wc_str() );
        }

        ::FreeLibrary( hWinInet );
    }

    HMODULE hUrlMon = ::LoadLibraryW( L"urlmon.dll" );
    if( !hUrlMon )
    {
        aErrOut = wxString::FromUTF8( "无法加载 urlmon.dll" );
        return false;
    }

    using FnURLDownloadToFileW = HRESULT( WINAPI* )( void*, LPCWSTR, LPCWSTR, DWORD, void* );
    auto fnDownload = reinterpret_cast<FnURLDownloadToFileW>(
            ::GetProcAddress( hUrlMon, "URLDownloadToFileW" ) );

    bool ok = false;
    if( fnDownload )
    {
        HRESULT hr = fnDownload( nullptr, aUrl.wc_str(), aDestPath.wc_str(), 0, nullptr );
        if( SUCCEEDED( hr ) && isValidLantuSymbolFile( aDestPath ) )
        {
            ok = true;
        }
        else
        {
            aErrOut = wxString::Format( wxS( "WinINet 0x%08lX" ), static_cast<unsigned long>( hr ) );
        }
    }
    else
    {
        aErrOut = wxString::FromUTF8( "未找到 URLDownloadToFileW" );
    }

    ::FreeLibrary( hUrlMon );
    return ok;
}
#endif

static long runLantuCurlAttempt( const wxString& aCurlExe, const wxString& aExtraFlags,
                                 const wxString& aUrl, const wxString& aDestPath, wxString& aErrOut )
{
    if( wxFileExists( aDestPath ) )
        wxRemoveFile( aDestPath );

    wxString cmd = wxString::Format(
            wxS( "%s -sS -g -L -f %s --connect-timeout 8 --max-time 20 -o \"%s\" \"%s\"" ),
            aCurlExe, aExtraFlags, aDestPath, aUrl );

    wxArrayString outLines;
    wxArrayString errLines;
    long          rc = wxExecute( cmd, outLines, errLines, wxEXEC_SYNC | wxEXEC_HIDE_CONSOLE );

    if( rc == 0 && isValidLantuSymbolFile( aDestPath ) )
        return 0;

    aErrOut.Clear();
    for( const wxString& line : errLines )
    {
        wxString trimmed = line;
        trimmed.Trim( true ).Trim( false );
        if( !trimmed.IsEmpty() )
        {
            aErrOut = trimmed;
            break;
        }
    }

    if( rc == 0 && !isValidLantuSymbolFile( aDestPath ) )
    {
        if( aErrOut.IsEmpty() )
            aErrOut = wxString::FromUTF8( "下载内容非有效符号文件" );
        return -2;
    }

    return rc;
}

// 🌟 多通道容错下载：直连抗35 curl -> Windows 浏览器同款 WinINet -> 走代理 curl -> 通用兼容 curl
static bool downloadLantuSymbolFile( const wxString& aRawUrl, const wxString& aDestPath,
                                     long& aOutCode, wxString& aOutDetail )
{
    wxString rawUrl = aRawUrl;
    rawUrl.Trim( true ).Trim( false );
    rawUrl.Replace( wxS( "\"" ), wxS( "" ) );

    wxString encodedUrl = encodeLantuOssUrlPath( rawUrl );

    std::vector<wxString> candidateUrls;
    candidateUrls.push_back( encodedUrl );
    if( encodedUrl != rawUrl )
        candidateUrls.push_back( rawUrl );

    wxString sysCurlExe = wxS( "curl" );
#ifdef __WXMSW__
    const wxString winSysCurl = wxS( "C:\\Windows\\System32\\curl.exe" );
    if( wxFileExists( winSysCurl ) )
        sysCurlExe = wxS( "\"C:\\Windows\\System32\\curl.exe\"" );
#endif

    aOutCode = -1;
    aOutDetail.Clear();

    for( const wxString& url : candidateUrls )
    {
        wxString errDetail;

#ifdef __WXMSW__
        // 1. 优先用 Windows 自带 curl：绕过代理 + 跳过 Schannel 证书吊销检查 + 强制 HTTP/1.1（专治错误码 35）
        long rc = runLantuCurlAttempt( sysCurlExe,
                                       wxS( "--http1.1 --ssl-no-revoke --noproxy \"*\" --retry 1" ),
                                       url, aDestPath, errDetail );
        if( rc == 0 )
            return true;

        aOutCode   = rc;
        aOutDetail = errDetail;

        // 2. 立即回退 Windows 原生 WinINet 通道（与 Edge/浏览器共用 TLS 与代理配置，彻底兜底）
        wxString winInetErr;
        if( downloadLantuFileWinInet( url, aDestPath, winInetErr ) )
            return true;

        // 3. 尝试走系统代理的 curl（兼容必须通过企业代理上网的环境）
        rc = runLantuCurlAttempt( sysCurlExe, wxS( "--http1.1 --ssl-no-revoke" ),
                                  url, aDestPath, errDetail );
        if( rc == 0 )
            return true;

        if( !errDetail.IsEmpty() )
        {
            aOutCode   = rc;
            aOutDetail = errDetail;
        }
#endif

        // 4. 通用 curl 兼容兜底（不带 Windows 专属参数，兼容 OpenSSL / Linux / macOS）
        long fallbackRc = runLantuCurlAttempt( wxS( "curl" ), wxS( "--http1.1 --noproxy \"*\"" ),
                                               url, aDestPath, errDetail );
        if( fallbackRc == 0 )
            return true;

        fallbackRc = runLantuCurlAttempt( wxS( "curl" ), wxS( "--http1.1" ),
                                          url, aDestPath, errDetail );
        if( fallbackRc == 0 )
            return true;

        if( aOutDetail.IsEmpty() && !errDetail.IsEmpty() )
        {
            aOutCode   = fallbackRc;
            aOutDetail = errDetail;
        }
        else if( aOutCode == -1 )
        {
            aOutCode = fallbackRc;
        }
    }

    return false;
}

} // namespace

SCH_DRAWING_TOOLS::SCH_DRAWING_TOOLS() :
        SCH_TOOL_BASE<SCH_EDIT_FRAME>( "eeschema.InteractiveDrawing" ),
        m_lastSheetPinType( LABEL_FLAG_SHAPE::L_INPUT ),
        m_lastGlobalLabelShape( LABEL_FLAG_SHAPE::L_INPUT ),
        m_lastNetClassFlagShape( LABEL_FLAG_SHAPE::F_ROUND ),
        m_lastTextOrientation( SPIN_STYLE::RIGHT ),
        m_lastTextBold( false ),
        m_lastTextItalic( false ),
        m_lastTextAngle( ANGLE_0 ),
        m_lastTextHJustify( GR_TEXT_H_ALIGN_CENTER ),
        m_lastTextVJustify( GR_TEXT_V_ALIGN_CENTER ),
        m_mruPath( wxEmptyString ),
        m_lastAutoLabelRotateOnPlacement( false ),
        m_mode( MODE::NONE ),
        m_inDrawingTool( false )
{
}

bool SCH_DRAWING_TOOLS::Init()
{
    SCH_TOOL_BASE::Init();

    auto belowRootSheetCondition =
            [this]( const SELECTION& aSel )
            {
                return m_frame->GetCurrentSheet().Last() != &m_frame->Schematic().Root();
            };

    // some interactive drawing tools can undo the last point
    auto canUndoPoint =
            [this]( const SELECTION& aSel )
            {
                return ( m_mode == MODE::RULE_AREA );
            };

    auto inDrawingRuleArea =
            [this]( const SELECTION& aSel )
            {
                return m_mode == MODE::RULE_AREA;
            };

    CONDITIONAL_MENU& ctxMenu = m_menu->GetMenu();

    // clang-format off
    ctxMenu.AddItem( SCH_ACTIONS::leaveSheet,      belowRootSheetCondition, 150 );
    ctxMenu.AddItem( SCH_ACTIONS::closeOutline,    inDrawingRuleArea,       200 );
    ctxMenu.AddItem( ACTIONS::deleteLastPoint,     canUndoPoint,            200 );
    // clang-format on

    // 🌟 蓝兔智营：接收来自底部信息栏「器件详情」弹窗的放至原理图请求
    if( SCH_EDIT_FRAME* schFrame = m_frame ? m_frame : getEditFrame<SCH_EDIT_FRAME>() )
    {
        auto& boundFrames = getBoundDetailPlaceFrames();

        if( boundFrames.insert( schFrame ).second )
        {
            schFrame->Bind( wxEVT_THREAD,
                            [this, schFrame]( wxThreadEvent& aEvt )
                            {
                                LANTU_DIRECT_PLACE_REQ req;

                                if( !parseLantuPlaceSymbolPayload( aEvt.GetString(), req ) )
                                {
                                    aEvt.Skip();
                                    return;
                                }

                                getPendingDirectPlaceMap()[schFrame] = std::move( req );

                                schFrame->CallAfter( [this, schFrame]()
                                {
                                    if( m_toolMgr )
                                    {
                                        m_toolMgr->RunAction( ACTIONS::cancelInteractive );
                                        m_toolMgr->PostAction( SCH_ACTIONS::placeSymbol );
                                    }

                                    if( wxWindow* canvas = schFrame->GetToolCanvas() )
                                        canvas->SetFocus();
                                } );
                            },
                            kLantuDetailPlaceEventId );

            schFrame->Bind( wxEVT_DESTROY,
                            [schFrame]( wxWindowDestroyEvent& aEvt )
                            {
                                if( aEvt.GetWindow() == schFrame )
                                {
                                    getBoundDetailPlaceFrames().erase( schFrame );
                                    getPendingDirectPlaceMap().erase( schFrame );
                                }

                                aEvt.Skip();
                            } );
        }
    }

    return true;
}

// ==========================================
// 🚀 蓝兔智营：内嵌商城对话框类 (持久化会话缓存版，对标嘉立创 EDA)
// ==========================================
class DIALOG_LANTU_MALL : public wxDialog
{
public:
    wxString m_selectedLibId;
    wxString m_symbolUrl;
    wxString m_fpUrl;
    wxString m_fpName;

    static constexpr const char* kMallUrl = "https://lantubom.com/search?action=select_symbol";

    static DIALOG_LANTU_MALL* GetOrCreate( wxWindow* aParent )
    {
        auto& cache = getDialogCache();
        auto  it    = cache.find( aParent );

        if( it != cache.end() && it->second )
            return it->second;

        DIALOG_LANTU_MALL* dlg = new DIALOG_LANTU_MALL( aParent );
        cache[aParent] = dlg;
        return dlg;
    }

    explicit DIALOG_LANTU_MALL( wxWindow* parent )
        : wxDialog( parent, wxID_ANY, wxString::FromUTF8( "蓝兔智营 - 云端元器件商城" ),
                    wxDefaultPosition, wxSize( 1200, 800 ),
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMAXIMIZE_BOX ),
          m_ownerKey( parent ),
          m_webView( nullptr ),
          m_pageLoadFailed( false )
    {
        wxBoxSizer* sizer = new wxBoxSizer( wxVERTICAL );

        // 1. 先加载空页面，确保注入 LantuEdaBridge 后再跳转，防止前端找不到对象 (严格使用 wxS 包裹)
        m_webView = wxWebView::New( this, wxID_ANY, wxS( "about:blank" ) );

        if( m_webView )
        {
            sizer->Add( m_webView, 1, wxEXPAND, 0 );

            // 🌟 开启 F12 开发者工具权限，方便排查前端和通信问题
            m_webView->EnableAccessToDevTools( true );

            m_webView->AddScriptMessageHandler( wxS( "LantuEdaBridge" ) );
            Bind( wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &DIALOG_LANTU_MALL::OnWebMessage, this );

            // 拦截新窗口跳转（如数据手册），调用系统默认浏览器打开
            Bind( wxEVT_WEBVIEW_NEWWINDOW, &DIALOG_LANTU_MALL::OnNewWindow, this );
            Bind( wxEVT_WEBVIEW_LOADED, &DIALOG_LANTU_MALL::OnWebLoaded, this );
            Bind( wxEVT_WEBVIEW_ERROR, &DIALOG_LANTU_MALL::OnWebError, this );

            // 跳转到真实地址（仅首次打开加载，后续复用保留全部搜索列表与滚动位置）
            m_webView->LoadURL( wxString::FromUTF8( kMallUrl ) );
        }

        // 关闭时只隐藏不销毁，下次按 A 键秒开并保留上次搜索结果与窗口尺寸
        Bind( wxEVT_CLOSE_WINDOW, &DIALOG_LANTU_MALL::OnCloseWindow, this );
        Bind( wxEVT_SHOW, &DIALOG_LANTU_MALL::OnShow, this );
        Bind( wxEVT_CHAR_HOOK, &DIALOG_LANTU_MALL::OnCharHook, this );

        SetSizer( sizer );
        Center();
    }

    ~DIALOG_LANTU_MALL() override
    {
        auto& cache = getDialogCache();
        auto  it    = cache.find( m_ownerKey );

        if( it != cache.end() && it->second == this )
            cache.erase( it );
    }

    void PrepareForReuse()
    {
        m_selectedLibId.Clear();
        m_symbolUrl.Clear();
        m_fpUrl.Clear();
        m_fpName.Clear();

        if( m_webView )
        {
            wxString curUrl = m_webView->GetCurrentURL();
            if( m_pageLoadFailed || curUrl.IsEmpty() || curUrl == wxS( "about:blank" ) )
            {
                m_pageLoadFailed = false;
                m_webView->LoadURL( wxString::FromUTF8( kMallUrl ) );
            }
        }
    }

    void OnWebMessage( wxWebViewEvent& event )
    {
        // 过滤掉非自身消息
        if( event.GetMessageHandler() != wxS( "LantuEdaBridge" ) && event.GetMessageHandler() != wxS( "" ) )
        {
            return;
        }

        wxString msg = event.GetString();

        // 兼容某些内核发来带有两端引号的序列化字符串
        if( msg.StartsWith( wxS( "\"" ) ) && msg.EndsWith( wxS( "\"" ) ) )
        {
            msg = msg.Mid( 1, msg.Length() - 2 );
            msg.Replace( wxS( "\\\"" ), wxS( "\"" ) );
        }

        try
        {
            auto j = nlohmann::json::parse( msg.ToStdString() );

            // 如果被二次序列化成了字符串，优雅地再解析一次
            if( j.is_string() )
            {
                j = nlohmann::json::parse( j.get<std::string>() );
            }

            // 兼容 Windows WebView2 包装对象
            if( j.contains( "type" ) && j["type"] == "LantuEdaBridge" && j.contains( "body" ) )
            {
                j = nlohmann::json::parse( j["body"].get<std::string>() );
            }

            if( j.contains( "action" ) && j["action"] == "place_symbol" )
            {
                // 【规范修复】：严格使用 wxString::FromUTF8 解析 std::string 到 wxString，避开隐式转换
                if( j.contains( "lib_id" ) )
                    m_selectedLibId = wxString::FromUTF8( j["lib_id"].get<std::string>() );
                if( j.contains( "sym_url" ) )
                    m_symbolUrl = wxString::FromUTF8( j["sym_url"].get<std::string>() );
                if( j.contains( "fp_url" ) )
                    m_fpUrl = wxString::FromUTF8( j["fp_url"].get<std::string>() );
                if( j.contains( "fp_name" ) )
                    m_fpName = wxString::FromUTF8( j["fp_name"].get<std::string>() );

                if( IsModal() )
                    EndModal( wxID_OK );
                else
                    Hide();
            }
        }
        catch( ... ) {}
    }

    void OnNewWindow( wxWebViewEvent& event )
    {
        wxLaunchDefaultBrowser( event.GetURL() );
        event.Veto();
    }

private:
    static std::unordered_map<wxWindow*, DIALOG_LANTU_MALL*>& getDialogCache()
    {
        static auto* s_cache = new std::unordered_map<wxWindow*, DIALOG_LANTU_MALL*>();
        return *s_cache;
    }

    void OnWebLoaded( wxWebViewEvent& event )
    {
        wxString url = event.GetURL();
        if( !url.IsEmpty() && url != wxS( "about:blank" ) )
            m_pageLoadFailed = false;

        event.Skip();
    }

    void OnWebError( wxWebViewEvent& event )
    {
        m_pageLoadFailed = true;
        event.Skip();
    }

    void OnCloseWindow( wxCloseEvent& )
    {
        if( IsModal() )
            EndModal( wxID_CANCEL );
        else
            Hide();
    }

    void OnShow( wxShowEvent& event )
    {
        if( event.IsShown() && m_webView )
        {
            // 解决 Windows WebView2 隐藏后再次 ShowModal 时的边界同步与输入焦点问题
            CallAfter( [this]()
            {
                if( IsShown() && m_webView )
                {
                    Layout();
                    SendSizeEvent();
                    m_webView->Refresh();
                    m_webView->SetFocus();
                }
            } );
        }

        event.Skip();
    }

    void OnCharHook( wxKeyEvent& event )
    {
        if( event.GetKeyCode() == WXK_ESCAPE && IsModal() )
        {
            EndModal( wxID_CANCEL );
            return;
        }

        event.Skip();
    }

    wxWindow*  m_ownerKey;
    wxWebView* m_webView;
    bool       m_pageLoadFailed;
};


#include <wx/filename.h>
#include <sch_io/sch_io_mgr.h>
#include <sch_io/sch_io.h>

int SCH_DRAWING_TOOLS::PlaceSymbol( const TOOL_EVENT& aEvent )
{
    const SCH_ACTIONS::PLACE_SYMBOL_PARAMS& toolParams = aEvent.Parameter<SCH_ACTIONS::PLACE_SYMBOL_PARAMS>();

    SCH_SYMBOL* symbol = toolParams.m_Symbol;

    // 🌟 蓝兔智营修改 1：默认单次放置完成后自动退出工具回到箭头模式
    bool placeOneOnly = true;

    SYMBOL_LIBRARY_FILTER       filter;
    std::vector<PICKED_SYMBOL>* historyList = nullptr;
    bool                        ignorePrimePosition = false;
    COMMON_SETTINGS*            common_settings = Pgm().GetCommonSettings();
    SCHEMATIC_SETTINGS&         schSettings = m_frame->Schematic().Settings();
    SCH_SCREEN*                 screen = m_frame->GetScreen();
    bool                        keepSymbol = false;
    bool                        placeAllUnits = toolParams.m_PlaceAllUnits;

    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    EE_GRID_HELPER        grid( m_toolMgr );
    VECTOR2I              cursorPos;

    SCH_SHEET_LIST hierarchy = m_frame->Schematic().Hierarchy();
    SCH_SHEET_LIST newInstances = hierarchy.FindAllSheetsForScreen( m_frame->GetCurrentSheet().LastScreen() );
    newInstances.SortByPageNumbers();

    SCH_REFERENCE_LIST existingRefs;
    hierarchy.GetSymbols( existingRefs, SYMBOL_FILTER_ALL );
    existingRefs.SortByReferenceOnly();

    if( aEvent.IsAction( &SCH_ACTIONS::placeSymbol ) )
    {
        historyList = &m_symbolHistoryList;
    }
    else if (aEvent.IsAction( &SCH_ACTIONS::placePower ) )
    {
        historyList = &m_powerHistoryList;
        filter.FilterPowerSymbols( true );
    }
    else
    {
        wxFAIL_MSG( "PlaceSymbol(): unexpected request" );
    }

    TOOL_EVENT         originalEvent = aEvent;
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto addSymbol =
            [this]( SCH_SYMBOL* aSymbol )
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );
                m_selectionTool->AddItemToSel( aSymbol );

                aSymbol->SetFlags( IS_NEW | IS_MOVING );

                m_view->ClearPreview();
                m_view->AddToPreview( aSymbol, false );

                aSymbol->SetFlags( IS_MOVING );
                m_toolMgr->PostAction( ACTIONS::refreshPreview );
            };

    auto setCursor =
            [&]()
            {
                m_frame->GetCanvas()->SetCurrentCursor( symbol ? KICURSOR::MOVING : KICURSOR::COMPONENT );
            };

    auto cleanup =
            [&]()
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );
                m_view->ClearPreview();
                delete symbol;
                symbol = nullptr;

                existingRefs.Clear();
                hierarchy.GetSymbols( existingRefs, SYMBOL_FILTER_ALL );
                existingRefs.SortByReferenceOnly();
            };

    auto annotate =
            [&]()
            {
                EESCHEMA_SETTINGS* cfg = m_frame->eeconfig();

                for( SCH_SHEET_PATH& instance : newInstances )
                {
                    SCH_REFERENCE newReference( symbol, instance );
                    SCH_REFERENCE_LIST refs;
                    refs.AddItem( newReference );
                    refs.SetRefDesTracker( schSettings.m_refDesTracker );

                    if( cfg->m_AnnotatePanel.automatic || newReference.AlwaysAnnotate() )
                    {
                        refs.ReannotateByOptions( (ANNOTATE_ORDER_T) schSettings.m_AnnotateSortOrder,
                                                  (ANNOTATE_ALGO_T) schSettings.m_AnnotateMethod,
                                                  schSettings.m_AnnotateStartNum, existingRefs, false,
                                                  &hierarchy );

                        refs.UpdateAnnotation();

                        for( size_t i = 0; i < refs.GetCount(); i++ )
                            existingRefs.AddItem( refs[i] );
                    }
                }

                m_frame->GetCurrentSheet().UpdateAllScreenReferences();
            };

    Activate();

    getViewControls()->ShowCursor( true );
    setCursor();

    if( symbol )
    {
        addSymbol( symbol );

        if( toolParams.m_Reannotate )
            annotate();

        SCH_REFERENCE placedSymbolReference( symbol, m_frame->GetCurrentSheet() );
        existingRefs.AddItem( placedSymbolReference );
        existingRefs.SortByReferenceOnly();

        getViewControls()->WarpMouseCursor( getViewControls()->GetMousePosition( false ) );
    }
    else if( hasPendingDirectPlace( m_frame ) )
    {
        m_toolMgr->PrimeTool( { 0, 0 } );
        ignorePrimePosition = true;
    }
    else if( aEvent.HasPosition() )
    {
        m_toolMgr->PrimeTool( aEvent.Position() );
    }
    else if( common_settings->m_Input.immediate_actions && !aEvent.IsReactivate() )
    {
        m_toolMgr->PrimeTool( { 0, 0 } );
        ignorePrimePosition = true;
    }

    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_CONNECTABLE );
        controls->ForceCursorPosition( true, cursorPos );

        bool isSyntheticClick = symbol && evt->IsActivate() && evt->HasPosition() && evt->Matches( aEvent );

        if( evt->IsCancelInteractive() || ( symbol && evt->IsAction( &ACTIONS::undo ) ) )
        {
            m_frame->GetInfoBar()->Dismiss();

            if( symbol )
                cleanup();

            // 🌟 蓝兔智营修改 2：按 ESC 取消时直接 break 彻底退出放置工具，绝不留在后台等待下次左键点击
            break;
        }
        else if( evt->IsActivate() && !isSyntheticClick )
        {
            if( symbol && evt->IsMoveTool() )
            {
                evt->SetPassEvent( false );
                continue;
            }

            if( symbol )
            {
                m_frame->ShowInfoBarMsg( _( "Press <ESC> to cancel symbol creation." ) );
                evt->SetPassEvent( false );
                continue;
            }

            if( evt->IsMoveTool() )
            {
                frame()->PushTool( originalEvent );
            }

            break;
        }
        else if( evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                || isSyntheticClick
                || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick ) )
        {
            if( !symbol )
            {
                // 只在放置常规符号(快捷键A)时触发商城，放置电源符号(快捷键P)暂时跳过
                if ( !aEvent.IsAction( &SCH_ACTIONS::placeSymbol ) ) {
                    m_frame->ShowInfoBarError(_("电源等其他符号请使用原生库。"));
                    break;
                }

                m_toolMgr->RunAction( ACTIONS::selectionClear );

                int      dialogResult = wxID_CANCEL;
                wxString selectedLibId;
                wxString symbolUrl;
                wxString fpUrl;
                wxString fpName;

                LANTU_DIRECT_PLACE_REQ directReq;

                if( takePendingDirectPlace( m_frame, directReq ) )
                {
                    dialogResult  = wxID_OK;
                    selectedLibId = directReq.libId;
                    symbolUrl     = directReq.symbolUrl;
                    fpUrl         = directReq.fpUrl;
                    fpName        = directReq.fpName;
                }
                else
                {
                    RunMainStack( [&]() {
                        DIALOG_LANTU_MALL* mallDialog = DIALOG_LANTU_MALL::GetOrCreate( m_frame );
                        if( !mallDialog )
                            return;

                        mallDialog->PrepareForReuse();
                        dialogResult = mallDialog->ShowModal();

                        if( dialogResult == wxID_OK )
                        {
                            selectedLibId = mallDialog->m_selectedLibId;
                            symbolUrl     = mallDialog->m_symbolUrl;
                            fpUrl         = mallDialog->m_fpUrl;
                            fpName        = mallDialog->m_fpName;
                        }
                    } );
                }

                if( dialogResult != wxID_OK || selectedLibId.IsEmpty() || symbolUrl.IsEmpty() )
                {
                    // 🌟 蓝兔智营修改 3：直接关闭商城窗口（点右上角 X 或取消）时，立即 break 退出工具！
                    // 解决关闭窗口后点画布空白处再次弹窗的 Bug
                    break;
                }

                m_frame->ShowInfoBarMsg( _( "正在从云端下载模型..." ) );

                wxString safeLibId = selectedLibId;
                safeLibId.Replace( wxS( "/" ), wxS( "_" ) );
                safeLibId.Replace( wxS( "\\" ), wxS( "_" ) );

                wxString safeFileStem = safeLibId;
                safeFileStem.Replace( wxS( ":" ), wxS( "_" ) );
                safeFileStem.Replace( wxS( "*" ), wxS( "_" ) );
                safeFileStem.Replace( wxS( "?" ), wxS( "_" ) );
                safeFileStem.Replace( wxS( "\"" ), wxS( "_" ) );
                safeFileStem.Replace( wxS( "<" ), wxS( "_" ) );
                safeFileStem.Replace( wxS( ">" ), wxS( "_" ) );
                safeFileStem.Replace( wxS( "|" ), wxS( "_" ) );

                wxString tempDir = wxFileName::GetTempDir();
                wxString tempFilePath = tempDir + wxFileName::GetPathSeparator() + safeFileStem + wxS( ".kicad_sym" );

                long     dlErrCode = 0;
                wxString dlErrDetail;

                if( !downloadLantuSymbolFile( symbolUrl, tempFilePath, dlErrCode, dlErrDetail ) )
                {
                    if( dlErrDetail.Length() > 140 )
                        dlErrDetail = dlErrDetail.Left( 140 ) + wxS( "..." );

                    wxString errMsg = dlErrDetail.IsEmpty()
                                              ? wxString::Format( wxString::FromUTF8( "❌ 模型下载失败！错误码: %ld" ), dlErrCode )
                                              : wxString::Format( wxString::FromUTF8( "❌ 模型下载失败！错误码: %ld (%s)" ),
                                                                  dlErrCode, dlErrDetail );
                    m_frame->ShowInfoBarError( errMsg );
                    // 🌟 下载失败也直接 break 退出工具
                    break;
                }

                std::unique_ptr<LIB_SYMBOL> safeLibSymbol;
                try 
                {
                    std::unique_ptr<SCH_IO> pi( SCH_IO_MGR::FindPlugin( SCH_IO_MGR::SCH_KICAD ) );
                    if ( pi )
                    {
                        wxArrayString aliases;
                        pi->EnumerateSymbolLib( aliases, tempFilePath );
                        
                        if( !aliases.IsEmpty() ) 
                        {
                            LIB_SYMBOL* cachedSymbol = pi->LoadSymbol( tempFilePath, aliases[0] );
                            
                            if( cachedSymbol )
                            {
                                safeLibSymbol = std::make_unique<LIB_SYMBOL>( *cachedSymbol );
                                
                                LIB_ID dynamicLibId;
                                wxString fullId = wxS("LantuBOM:") + safeLibId;
                                dynamicLibId.Parse( fullId, false );
                                safeLibSymbol->SetLibId( dynamicLibId );

                                // 🌟 仅居中原理图符号局部原点到鼠标正中心，不影响 PCB 封装与贴片坐标
                                recenterLantuLibSymbol( *safeLibSymbol );
                            }
                        }
                    }
                } 
                catch( ... ) 
                {
                    m_frame->ShowInfoBarError( _( "❌ 云端模型解析异常！" ) );
                    break;
                }

                if( !safeLibSymbol )
                {
                    m_frame->ShowInfoBarError( _( "❌ 解析成功但模型为空，该文件可能已损坏！" ) );
                    break;
                }

                m_frame->GetInfoBar()->Dismiss(); 

                PICKED_SYMBOL sel;
                sel.LibId = safeLibSymbol->GetLibId();
                sel.KeepSymbol = false;
                sel.PlaceAllUnits = ( safeLibSymbol->GetUnitCount() > 1 );

                keepSymbol = sel.KeepSymbol;
                placeAllUnits = sel.PlaceAllUnits;
                placeOneOnly = true;

                if( evt->IsPrime() && !ignorePrimePosition )
                {
                    cursorPos = grid.Align( evt->Position(), GRID_HELPER_GRIDS::GRID_CONNECTABLE );
                    getViewControls()->WarpMouseCursor( cursorPos, true );
                }
                else
                {
                    getViewControls()->PinCursorInsideNonAutoscrollArea( true );
                    cursorPos = grid.Align( getViewControls()->GetMousePosition(),
                                            GRID_HELPER_GRIDS::GRID_CONNECTABLE );
                }

                symbol = new SCH_SYMBOL( *safeLibSymbol, &m_frame->GetCurrentSheet(), sel, cursorPos, &m_frame->Schematic() );

                if ( !fpName.IsEmpty() )
                {
                    wxString newFpName = wxS("LantuBOM:") + selectedLibId + wxS("_") + fpName;
                    
                    if ( SCH_FIELD* fpField = symbol->GetField( FIELD_T::FOOTPRINT ) )
                    {
                        fpField->SetText( newFpName );
                    }
                }

                addSymbol( symbol );
                annotate();

                SCH_REFERENCE placedSymbolReference( symbol, m_frame->GetCurrentSheet() );
                existingRefs.AddItem( placedSymbolReference );
                existingRefs.SortByReferenceOnly();

                if( m_frame->eeconfig()->m_AutoplaceFields.enable )
                {
                    symbol->AutoplaceFields( nullptr, AUTOPLACE_AUTO );
                }

                setCursor();
            }
            else
            {
                m_view->ClearPreview();
                m_frame->AddToScreen( symbol, screen );

                if( m_frame->eeconfig()->m_AutoplaceFields.enable )
                    symbol->AutoplaceFields( screen, AUTOPLACE_AUTO );

                m_frame->SaveCopyForRepeatItem( symbol );

                SCH_COMMIT commit( m_toolMgr );
                commit.Added( symbol, screen );

                SCH_LINE_WIRE_BUS_TOOL* lwbTool = m_toolMgr->GetTool<SCH_LINE_WIRE_BUS_TOOL>();
                lwbTool->TrimOverLappingWires( &commit, &m_selectionTool->GetSelection() );
                lwbTool->AddJunctionsIfNeeded( &commit, &m_selectionTool->GetSelection() );

                commit.Push( _( "Place Symbol" ) );

                if( placeOneOnly && !placeAllUnits )
                    break;

                SCH_SYMBOL* nextSymbol = nullptr;

                if( keepSymbol || placeAllUnits )
                {
                    SCH_REFERENCE currentReference( symbol, m_frame->GetCurrentSheet() );
                    SCHEMATIC& schematic = m_frame->Schematic();

                    if( placeAllUnits )
                    {
                        const wxString currentRefStr = currentReference.GetRef();
                        const bool     isUnannotated = !currentRefStr.IsEmpty() && currentRefStr.Last() == '?';
                        const LIB_ID   symLibId = symbol->GetLibId();

                        auto unitOccupied =
                                [&]( int aUnit ) -> bool
                                {
                                    if( !isUnannotated )
                                    {
                                        SCH_REFERENCE candidate = currentReference;
                                        candidate.SetUnit( aUnit );
                                        return schematic.Contains( candidate );
                                    }

                                    return IsUnannotatedUnitOccupied( existingRefs, currentRefStr, symLibId, aUnit );
                                };

                        while( currentReference.GetUnit() <= symbol->GetUnitCount()
                               && unitOccupied( currentReference.GetUnit() ) )
                        {
                            currentReference.SetUnit( currentReference.GetUnit() + 1 );
                        }

                        if( currentReference.GetUnit() > symbol->GetUnitCount() )
                        {
                            currentReference.SetUnit( 1 );
                        }
                    }

                    if( keepSymbol || currentReference.GetUnit() > 1 )
                    {
                        nextSymbol = static_cast<SCH_SYMBOL*>( symbol->Duplicate( IGNORE_PARENT_GROUP ) );
                        nextSymbol->SetUnit( currentReference.GetUnit() );
                        nextSymbol->SetUnitSelection( currentReference.GetUnit() );

                        addSymbol( nextSymbol );
                        symbol = nextSymbol;

                        if( currentReference.GetUnit() == 1 )
                            annotate();

                        SCH_REFERENCE placedSymbolReference( symbol, m_frame->GetCurrentSheet() );
                        existingRefs.AddItem( placedSymbolReference );
                        existingRefs.SortByReferenceOnly();
                    }
                }

                symbol = nextSymbol;

                if( placeOneOnly && !symbol )
                    break;
            }
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            // 🌟 蓝兔智营修改 4：嘉立创风格右键取消当前悬空元件并直接退回普通箭头模式
            if( symbol )
                cleanup();

            break;
        }
        else if( evt->Category() == TC_COMMAND && evt->Action() == TA_CHOICE_MENU_CHOICE )
        {
            if( *evt->GetCommandId() >= ID_POPUP_SCH_SELECT_UNIT
                && *evt->GetCommandId() <= ID_POPUP_SCH_SELECT_UNIT_END )
            {
                int unit = *evt->GetCommandId() - ID_POPUP_SCH_SELECT_UNIT;
                if( symbol )
                {
                    m_frame->SelectUnit( symbol, unit );
                    m_toolMgr->PostAction( ACTIONS::refreshPreview );
                }
            }
            else if( *evt->GetCommandId() >= ID_POPUP_SCH_SELECT_BODY_STYLE
                     && *evt->GetCommandId() <= ID_POPUP_SCH_SELECT_BODY_STYLE_END )
            {
                int bodyStyle = ( *evt->GetCommandId() - ID_POPUP_SCH_SELECT_BODY_STYLE ) + 1;
                if( symbol && symbol->GetBodyStyle() != bodyStyle )
                {
                    m_frame->SelectBodyStyle( symbol, bodyStyle );
                    m_toolMgr->PostAction( ACTIONS::refreshPreview );
                }
            }
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                 || evt->IsAction( &SCH_ACTIONS::repeatDrawItem )
                 || evt->IsAction( &ACTIONS::paste ) )
        {
            if( symbol )
            {
                wxBell();
                continue;
            }
            evt->SetPassEvent();
            break;
        }
        else if( symbol && ( evt->IsAction( &ACTIONS::refreshPreview ) || evt->IsMotion() ) )
        {
            symbol->SetPosition( cursorPos );
            m_view->ClearPreview();
            m_view->AddToPreview( symbol, false );
            m_frame->SetMsgPanel( symbol );
        }
        else if( symbol && evt->IsAction( &ACTIONS::doDelete ) )
        {
            cleanup();
            break;
        }
        else if( symbol && (   evt->IsAction( &ACTIONS::redo )
                            || evt->IsAction( &SCH_ACTIONS::editWithLibEdit )
                            || evt->IsAction( &SCH_ACTIONS::changeSymbol ) ) )
        {
            wxBell();
        }
        else if( symbol
                 && ( evt->IsAction( &SCH_ACTIONS::properties ) || evt->IsAction( &SCH_ACTIONS::editReference )
                      || evt->IsAction( &SCH_ACTIONS::editValue ) || evt->IsAction( &SCH_ACTIONS::editFootprint )
                      || evt->IsAction( &SCH_ACTIONS::autoplaceFields ) || evt->IsAction( &SCH_ACTIONS::cycleBodyStyle )
                      || evt->IsAction( &SCH_ACTIONS::setExcludeFromBOM )
                      || evt->IsAction( &SCH_ACTIONS::setExcludeFromBoard )
                      || evt->IsAction( &SCH_ACTIONS::setExcludeFromSim )
                      || evt->IsAction( &SCH_ACTIONS::setExcludeFromPosFiles ) || evt->IsAction( &SCH_ACTIONS::setDNP )
                      || evt->IsAction( &SCH_ACTIONS::rotateCW ) || evt->IsAction( &SCH_ACTIONS::rotateCCW )
                      || evt->IsAction( &SCH_ACTIONS::mirrorV ) || evt->IsAction( &SCH_ACTIONS::mirrorH ) ) )
        {
            m_toolMgr->PostAction( ACTIONS::refreshPreview );
            evt->SetPassEvent();
        }
        else
        {
            evt->SetPassEvent();
        }

        getViewControls()->SetAutoPan( symbol != nullptr );
        getViewControls()->CaptureCursor( symbol != nullptr );
    }

    getViewControls()->SetAutoPan( false );
    getViewControls()->CaptureCursor( false );
    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );

    return 0;
}


int SCH_DRAWING_TOOLS::PlaceNextSymbolUnit( const TOOL_EVENT& aEvent )
{
    const SCH_ACTIONS::PLACE_SYMBOL_UNIT_PARAMS& params = aEvent.Parameter<SCH_ACTIONS::PLACE_SYMBOL_UNIT_PARAMS>();
    SCH_SYMBOL* symbol = params.m_Symbol;
    int requestedUnit = params.m_Unit;

    // TODO: get from selection
    if( !symbol )
    {
        static const std::vector<KICAD_T> symbolTypes = { SCH_SYMBOL_T };
        SCH_SELECTION& selection = m_selectionTool->RequestSelection( symbolTypes );

        if( selection.Size() != 1 )
        {
            m_frame->ShowInfoBarMsg( _( "Select a single symbol to place the next unit." ) );
            return 0;
        }

        wxCHECK( selection.Front()->Type() == SCH_SYMBOL_T, 0 );
        symbol = static_cast<SCH_SYMBOL*>( selection.Front() );
    }

    if( !symbol )
        return 0;

    if( !symbol->IsMultiUnit() )
    {
        m_frame->ShowInfoBarMsg( _( "This symbol has only one unit." ) );
        return 0;
    }

    const std::set<int> missingUnits = GetUnplacedUnitsForSymbol( *symbol );

    if( missingUnits.empty() )
    {
        m_frame->ShowInfoBarMsg( _( "All units of this symbol are already placed." ) );
        return 0;
    }

    int nextMissing;

    if( requestedUnit > 0 )
    {
        if( missingUnits.count( requestedUnit ) == 0 )
        {
            m_frame->ShowInfoBarMsg( _( "Requested unit already placed." ) );
            return 0;
        }

        nextMissing = requestedUnit;
    }
    else
    {
        // Find the lowest unit number that is missing
        nextMissing = *std::min_element( missingUnits.begin(), missingUnits.end() );
    }

    std::unique_ptr<SCH_SYMBOL> newSymbol = std::make_unique<SCH_SYMBOL>( *symbol );
    const SCH_SHEET_PATH&       sheetPath = m_frame->GetCurrentSheet();

    // Use SetUnitSelection(int) to update ALL instance references at once.
    // This is important for shared sheets where the same screen is used by multiple
    // sheet instances - we want the new symbol unit to appear correctly on all instances.
    newSymbol->SetUnitSelection( nextMissing );
    newSymbol->SetUnit( nextMissing );
    newSymbol->SetRefProp( symbol->GetRef( &sheetPath, false ) );

    // Post the new symbol - don't reannotate it - we set the reference ourselves
    m_toolMgr->PostAction( SCH_ACTIONS::placeSymbol, SCH_ACTIONS::PLACE_SYMBOL_PARAMS{ newSymbol.release(), false } );
    return 0;
}


/**
 * Pick the point a placed design block hangs from.
 *
 * A connection point keeps the pins on grid. Text does not, because it sits wherever it was
 * dragged. Taking the topmost leftmost one rather than the nearest to the mouse gives the
 * same anchor on every placement.
 */
static std::optional<VECTOR2I> designBlockAnchor( const std::vector<SCH_ITEM*>& aItems )
{
    std::optional<VECTOR2I> connectionAnchor;
    std::optional<VECTOR2I> positionAnchor;

    auto keepTopLeft =
            []( std::optional<VECTOR2I>& aBest, const VECTOR2I& aCandidate )
            {
                if( !aBest || aCandidate.y < aBest->y || ( aCandidate.y == aBest->y && aCandidate.x < aBest->x ) )
                    aBest = aCandidate;
            };

    for( SCH_ITEM* item : aItems )
    {
        if( item->Type() == SCH_GROUP_T )
            continue;

        for( const VECTOR2I& pt : item->GetConnectionPoints() )
            keepTopLeft( connectionAnchor, pt );

        keepTopLeft( positionAnchor, item->GetPosition() );
    }

    return connectionAnchor ? connectionAnchor : positionAnchor;
}


int SCH_DRAWING_TOOLS::ImportSheet( const TOOL_EVENT& aEvent )
{
    COMMON_SETTINGS*      common_settings = Pgm().GetCommonSettings();
    EESCHEMA_SETTINGS*    cfg = m_frame->eeconfig();
    SCHEMATIC_SETTINGS&   schSettings = m_frame->Schematic().Settings();
    SCH_SCREEN*           screen = m_frame->GetScreen();
    SCH_SHEET_PATH&       sheetPath = m_frame->GetCurrentSheet();

    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    EE_GRID_HELPER        grid( m_toolMgr );
    VECTOR2I              cursorPos;

    // Guard to reset forced cursor positioning on exit, regardless of error path
    struct RESET_FORCED_CURSOR_GUARD
    {
        KIGFX::VIEW_CONTROLS* m_controls;

        ~RESET_FORCED_CURSOR_GUARD()
        {
            m_controls->ForceCursorPosition( false );
        }
    };

    RESET_FORCED_CURSOR_GUARD forcedCursorGuard{ controls };

    if( !cfg || !common_settings )
        return 0;

    if( m_inDrawingTool )
        return 0;

    bool placingDesignBlock = aEvent.IsAction( &SCH_ACTIONS::placeDesignBlock );

    std::unique_ptr<DESIGN_BLOCK> designBlock;
    wxString                      sheetFileName = wxEmptyString;

    if( placingDesignBlock )
    {
        SCH_DESIGN_BLOCK_PANE* designBlockPane = m_frame->GetDesignBlockPane();

        if( designBlockPane->GetSelectedLibId().IsValid() )
        {
            designBlock.reset( designBlockPane->GetDesignBlock( designBlockPane->GetSelectedLibId(), true, true ) );

            if( !designBlock )
                return 0;

            sheetFileName = designBlock->GetSchematicFile();

            if( sheetFileName.IsEmpty() || !wxFileExists( sheetFileName ) )
            {
                m_frame->ShowInfoBarError( _( "Design block has no schematic to place." ), true );
                return 0;
            }
        }
    }
    else
    {
        wxString* importSourceFile = aEvent.Parameter<wxString*>();

        if( importSourceFile != nullptr )
            sheetFileName = *importSourceFile;
    }

    auto setCursor =
            [&]()
            {
                m_frame->GetCanvas()->SetCurrentCursor( designBlock ? KICURSOR::MOVING
                                                                    : KICURSOR::COMPONENT );
            };

    auto placeSheetContents =
            [&]()
            {
                SCH_COMMIT          commit( m_toolMgr );
                SCH_SELECTION_TOOL* selectionTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();

                EDA_ITEMS newItems;
                bool      keepAnnotations = cfg->m_DesignBlockChooserPanel.keep_annotations;
                bool      placeAsGroup = cfg->m_DesignBlockChooserPanel.place_as_group;

                selectionTool->ClearSelection();

                // Mark all existing items on the screen so we don't select them after appending
                for( EDA_ITEM* item : screen->Items() )
                    item->SetFlags( SKIP_STRUCT );

                if( !m_frame->LoadSheetFromFile( sheetPath.Last(), &sheetPath, sheetFileName, true,
                                                 placingDesignBlock ) )
                {
                    return false;
                }

                m_frame->SetSheetNumberAndCount();

                m_frame->SyncView();
                m_frame->OnModify();
                m_frame->HardRedraw(); // Full reinit of the current screen and the display.

                SCH_GROUP* group = nullptr;

                if( placeAsGroup )
                {
                    group = new SCH_GROUP( screen );

                    wxString baseName;

                    if( designBlock )
                    {
                        baseName = designBlock->GetLibId().GetLibItemName().wx_str();
                        group->SetDesignBlockLibId( designBlock->GetLibId() );
                    }
                    else
                    {
                        baseName = wxFileName( sheetFileName ).GetName();
                    }

                    group->SetName( UniqueGroupName( screen, baseName ) );
                }

                bool autoAnnotate = !keepAnnotations && cfg->m_AnnotatePanel.automatic;

                // Select all new items
                for( EDA_ITEM* item : screen->Items() )
                {
                    if( !item->HasFlag( SKIP_STRUCT ) )
                    {
                        // When auto-annotating, preserve original refs so that
                        // AnnotateSymbols can build correct locked groups for
                        // multi-unit symbols before assigning new references.
                        // Clearing first would leave locked groups empty, causing
                        // units from different same-value arrays to get mixed.
                        if( item->Type() == SCH_SYMBOL_T && !keepAnnotations && !autoAnnotate )
                            static_cast<SCH_SYMBOL*>( item )->ClearAnnotation( &sheetPath, false );

                        if( item->Type() == SCH_LINE_T )
                            item->SetFlags( STARTPOINT | ENDPOINT );

                        if( !item->GetParentGroup() )
                        {
                            if( placeAsGroup )
                                group->AddItem( item );

                            newItems.emplace_back( item );
                        }

                        commit.Added( item, screen );
                    }
                    else
                    {
                        item->ClearFlags( SKIP_STRUCT );
                    }
                }

                if( placeAsGroup )
                {
                    commit.Add( group, screen );
                    selectionTool->AddItemToSel( group );
                }
                else
                {
                    selectionTool->AddItemsToSel( &newItems, true );
                }

                cursorPos = grid.Align( controls->GetMousePosition(),
                                        grid.GetSelectionGrid( selectionTool->GetSelection() ) );
                controls->ForceCursorPosition( true, cursorPos );

                std::vector<SCH_ITEM*>  blockItems = FlattenGroups( newItems );
                std::optional<VECTOR2I> anchorPos = designBlockAnchor( blockItems );
                VECTOR2I                delta = anchorPos ? cursorPos - *anchorPos : VECTOR2I( 0, 0 );

                // Will all be SCH_ITEMs as these were pulled from the screen->Items()
                for( EDA_ITEM* item : newItems )
                    static_cast<SCH_ITEM*>( item )->Move( delta );

                if( !keepAnnotations || placingDesignBlock )
                {
                    if( autoAnnotate )
                    {
                        NULL_REPORTER reporter;
                        m_frame->AnnotateSymbols( &commit, ANNOTATE_SELECTION,
                                                  (ANNOTATE_ORDER_T) schSettings.m_AnnotateSortOrder,
                                                  (ANNOTATE_ALGO_T) schSettings.m_AnnotateMethod,
                                                  true /* recursive */,
                                                  schSettings.m_AnnotateStartNum,
                                                  true /* aResetAnnotation */,
                                                  false, false, reporter, SYMBOL_FILTER_NON_POWER );
                    }

                    if( placingDesignBlock )
                    {
                        NULL_REPORTER reporter;

                        if( placeAsGroup )
                            selectionTool->AddItemToSel( group );
                        else
                            selectionTool->AddItemsToSel( &newItems, true );

                        m_frame->AnnotateSymbols( &commit, ANNOTATE_SELECTION,
                                                  (ANNOTATE_ORDER_T) schSettings.m_AnnotateSortOrder,
                                                  (ANNOTATE_ALGO_T) schSettings.m_AnnotateMethod, true /* recursive */,
                                                  schSettings.m_AnnotateStartNum, true /* aResetAnnotation */, false,
                                                  false, reporter, SYMBOL_FILTER_POWER );
                    }

                    // Annotation will clear selection, so we need to restore it
                    for( EDA_ITEM* item : newItems )
                    {
                        if( item->Type() == SCH_LINE_T )
                            item->SetFlags( STARTPOINT | ENDPOINT );
                    }

                    if( placeAsGroup )
                        selectionTool->AddItemToSel( group );
                    else
                        selectionTool->AddItemsToSel( &newItems, true );
                }

                // IS_NEW is what makes the move tool use the reference point set below, and
                // IS_MOVING stops the selection tool replacing it on the way there.
                for( SCH_ITEM* item : blockItems )
                    item->SetFlags( IS_NEW | IS_MOVING );

                if( group )
                    group->SetFlags( IS_NEW | IS_MOVING );

                selectionTool->GetSelection().SetReferencePoint( cursorPos );

                // Start moving selection, cancel undoes the insertion
                bool placed = m_toolMgr->RunSynchronousAction( SCH_ACTIONS::move, &commit );

                // Update our cursor position to the new location in case we're placing repeated copies
                cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_CONNECTABLE );

                if( placed )
                {
                    commit.Push( placingDesignBlock ? _( "Add Design Block" )
                                                    : _( "Import Schematic Sheet Content" ) );
                }
                else
                {
                    commit.Revert();
                }

                selectionTool->RebuildSelection();
                m_frame->UpdateHierarchyNavigator();

                return placed;
            };

    // Whether we are placing the sheet as a sheet, or as its contents, we need to get a filename
    // if we weren't provided one
    if( sheetFileName.IsEmpty() )
    {
        wxString path;
        wxString file;

        if (!placingDesignBlock)
        {
            if( sheetFileName.IsEmpty() )
            {
                path = wxPathOnly( m_frame->Prj().GetProjectFullName() );
                file = wxEmptyString;
            }
            else
            {
                path = wxPathOnly( sheetFileName );
                file = wxFileName( sheetFileName ).GetFullName();
            }

            // Open file chooser dialog even if we have been provided a file so the user
            // can select the options they want
            wxFileDialog dlg( m_frame, _( "Choose Schematic" ), path, file,
                              FILEEXT::KiCadSchematicFileWildcard(), wxFD_OPEN | wxFD_FILE_MUST_EXIST );

            FILEDLG_IMPORT_SHEET_CONTENTS dlgHook( cfg );
            dlg.SetCustomizeHook( dlgHook );

            KIPLATFORM::UI::AllowNetworkFileSystems( &dlg );

            if( dlg.ShowModal() == wxID_CANCEL )
                return 0;

            sheetFileName = dlg.GetPath();

            m_frame->GetDesignBlockPane()->UpdateCheckboxes();
        }

        if( sheetFileName.IsEmpty() )
            return 0;
    }

    // If we're placing sheet contents, we don't even want to run our tool loop, just add the items
    // to the canvas and run the move tool
    if( !cfg->m_DesignBlockChooserPanel.place_as_sheet )
    {
        while( placeSheetContents() && cfg->m_DesignBlockChooserPanel.repeated_placement )
        {}

        m_toolMgr->RunAction( ACTIONS::selectionClear );
        m_view->ClearPreview();
        return 0;
    }

    // We're placing a sheet as a sheet, we need to run a small tool loop to get the starting
    // coordinate of the sheet drawing
    SCOPED_TOOL_PUSHER raii( m_frame, aEvent );

    Activate();

    // Must be done after Activate() so that it gets set into the correct context
    getViewControls()->ShowCursor( true );

    // Set initial cursor
    setCursor();

    if( common_settings->m_Input.immediate_actions && !aEvent.IsReactivate() )
        m_toolMgr->PrimeTool( { 0, 0 } );

    // Main loop: keep receiving events
    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_CONNECTABLE );
        controls->ForceCursorPosition( true, cursorPos );

        // The tool hotkey is interpreted as a click when drawing
        bool isSyntheticClick = designBlock && evt->IsActivate() && evt->HasPosition() && evt->Matches( aEvent );

        if( evt->IsCancelInteractive() || ( designBlock && evt->IsAction( &ACTIONS::undo ) ) )
        {
            m_frame->GetInfoBar()->Dismiss();
            break;
        }
        else if( evt->IsActivate() && !isSyntheticClick )
        {
            m_frame->GetInfoBar()->Dismiss();
            break;
        }
        else if( evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                || isSyntheticClick
                || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick ) )
        {
            if( placingDesignBlock )
            {
                // drawSheet must delete designBlock
                m_toolMgr->PostAction( SCH_ACTIONS::drawSheetFromDesignBlock, designBlock.release() );
            }
            else
            {
                // drawSheet must delete sheetFileName
                m_toolMgr->PostAction( SCH_ACTIONS::drawSheetFromFile, new wxString( sheetFileName ) );
            }

            break;
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            // Warp after context menu only if dragging...
            if( !designBlock )
                m_toolMgr->VetoContextMenuMouseWarp();

            m_menu->ShowContextMenu( m_selectionTool->GetSelection() );
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                 || evt->IsAction( &SCH_ACTIONS::repeatDrawItem ) )
        {
            wxBell();
        }
        else
        {
            evt->SetPassEvent();
        }
    }

    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );
    return 0;
}


int SCH_DRAWING_TOOLS::PlaceImage( const TOOL_EVENT& aEvent )
{
    SCH_BITMAP*      image = aEvent.Parameter<SCH_BITMAP*>();
    bool             immediateMode = image != nullptr;
    bool             ignorePrimePosition = false;
    COMMON_SETTINGS* common_settings = Pgm().GetCommonSettings();

    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    EE_GRID_HELPER        grid( m_toolMgr );
    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    VECTOR2I              cursorPos;

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    // Add all the drawable symbols to preview
    if( image )
    {
        image->SetPosition( getViewControls()->GetCursorPosition() );
        m_view->ClearPreview();
        m_view->AddToPreview( image, false );   // Add, but not give ownership
    }

    TOOL_EVENT         originalEvent = aEvent;          // This can change out from under us when the event loop runs
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto setCursor =
            [&]()
            {
                if( image )
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::MOVING );
                else
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );
            };

    auto cleanup =
            [&]()
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );
                m_view->ClearPreview();
                m_view->RecacheAllItems();
                delete image;
                image = nullptr;
            };

    Activate();

    // Must be done after Activate() so that it gets set into the correct context
    getViewControls()->ShowCursor( true );

    // Set initial cursor
    setCursor();

    // Prime the pump
    if( image )
    {
        m_toolMgr->PostAction( ACTIONS::refreshPreview );
    }
    else if( aEvent.HasPosition() )
    {
        m_toolMgr->PrimeTool( aEvent.Position() );
    }
    else if( common_settings->m_Input.immediate_actions && !aEvent.IsReactivate() )
    {
        m_toolMgr->PrimeTool( { 0, 0 } );
        ignorePrimePosition = true;
    }

    // Main loop: keep receiving events
    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_GRAPHICS );
        controls->ForceCursorPosition( true, cursorPos );

        // The tool hotkey is interpreted as a click when drawing
        bool isSyntheticClick = image && evt->IsActivate() && evt->HasPosition() && evt->Matches( aEvent );

        if( evt->IsCancelInteractive() || ( image && evt->IsAction( &ACTIONS::undo ) ) )
        {
            m_frame->GetInfoBar()->Dismiss();

            if( image )
                cleanup();
            else
                break;

            if( immediateMode )
                break;
        }
        else if( evt->IsActivate() && !isSyntheticClick )
        {
            if( image && evt->IsMoveTool() )
            {
                // we're already moving our own item; ignore the move tool
                evt->SetPassEvent( false );
                continue;
            }

            if( image )
            {
                m_frame->ShowInfoBarMsg( _( "Press <ESC> to cancel image creation." ) );
                evt->SetPassEvent( false );
                continue;
            }

            if( evt->IsMoveTool() )
            {
                // Make sure we come back after the move tool is done
                m_frame->PushTool( originalEvent );
            }

            break;
        }
        else if( evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                || isSyntheticClick
                || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick ) )
        {
            if( !image )
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );

                wxFileDialog dlg( m_frame, _( "Choose Image" ), m_mruPath, wxEmptyString, FILEEXT::ImageFileWildcard(),
                                  wxFD_OPEN );

                KIPLATFORM::UI::AllowNetworkFileSystems( &dlg );

                bool cancelled = false;

                RunMainStack(
                        [&]()
                        {
                            cancelled = dlg.ShowModal() != wxID_OK;
                        } );

                if( cancelled )
                    continue;

                // If we started with a hotkey which has a position then warp back to that.
                // Otherwise update to the current mouse position pinned inside the autoscroll
                // boundaries.
                if( evt->IsPrime() && !ignorePrimePosition )
                {
                    cursorPos = grid.Align( evt->Position() );
                    getViewControls()->WarpMouseCursor( cursorPos, true );
                }
                else
                {
                    getViewControls()->PinCursorInsideNonAutoscrollArea( true );
                    cursorPos = getViewControls()->GetMousePosition();
                }

                wxString fullFilename = dlg.GetPath();
                m_mruPath = wxPathOnly( fullFilename );

                if( wxFileExists( fullFilename ) )
                    image = new SCH_BITMAP( cursorPos );

                if( !image || !image->GetReferenceImage().ReadImageFile( fullFilename ) )
                {
                    wxMessageBox( wxString::Format( _( "Could not load image from '%s'." ), fullFilename ) );
                    delete image;
                    image = nullptr;
                    continue;
                }

                image->SetFlags( IS_NEW | IS_MOVING );

                m_frame->SaveCopyForRepeatItem( image );

                m_view->ClearPreview();
                m_view->AddToPreview( image, false );   // Add, but not give ownership
                m_view->RecacheAllItems();              // Bitmaps are cached in Opengl

                m_selectionTool->AddItemToSel( image );

                getViewControls()->SetCursorPosition( cursorPos, false );
                setCursor();
            }
            else
            {
                SCH_COMMIT commit( m_toolMgr );
                commit.Add( image, m_frame->GetScreen() );
                commit.Push( _( "Place Image" ) );

                image = nullptr;
                m_toolMgr->PostAction( ACTIONS::activatePointEditor );

                m_view->ClearPreview();

                if( immediateMode )
                    break;
            }
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            // Warp after context menu only if dragging...
            if( !image )
                m_toolMgr->VetoContextMenuMouseWarp();

            m_menu->ShowContextMenu( m_selectionTool->GetSelection() );
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                 || evt->IsAction( &SCH_ACTIONS::repeatDrawItem )
                 || evt->IsAction( &ACTIONS::paste ) )
        {
            if( image )
            {
                // This doesn't really make sense; we'll just end up dragging a stack of
                // objects so we ignore the duplicate and just carry on.
                wxBell();
                continue;
            }

            // Exit.  The duplicate/repeat/paste will run in its own loop.
            evt->SetPassEvent();
            break;
        }
        else if( image && ( evt->IsAction( &ACTIONS::refreshPreview ) || evt->IsMotion() ) )
        {
            image->SetPosition( cursorPos );
            m_view->ClearPreview();
            m_view->AddToPreview( image, false );   // Add, but not give ownership
            m_view->RecacheAllItems();              // Bitmaps are cached in Opengl
            m_frame->SetMsgPanel( image );
        }
        else if( image && evt->IsAction( &ACTIONS::doDelete ) )
        {
            cleanup();
        }
        else if( image && evt->IsAction( &ACTIONS::redo ) )
        {
            wxBell();
        }
        else
        {
            evt->SetPassEvent();
        }

        // Enable autopanning and cursor capture only when there is an image to be placed
        getViewControls()->SetAutoPan( image != nullptr );
        getViewControls()->CaptureCursor( image != nullptr );
    }

    getViewControls()->SetAutoPan( false );
    getViewControls()->CaptureCursor( false );
    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );

    return 0;
}


int SCH_DRAWING_TOOLS::SingleClickPlace( const TOOL_EVENT& aEvent )
{
    VECTOR2I              cursorPos;
    KICAD_T               type = aEvent.Parameter<KICAD_T>();
    EE_GRID_HELPER        grid( m_toolMgr );
    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    SCH_ITEM*             previewItem;
    bool                  loggedInfoBarError = false;
    wxString              description;
    SCH_SCREEN*           screen = m_frame->GetScreen();
    bool                  allowRepeat = false;  // Set to true to allow new item repetition

    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    if( type == SCH_JUNCTION_T && aEvent.HasPosition() )
    {
        SCH_SELECTION& selection = m_selectionTool->GetSelection();
        SCH_LINE*      wire = dynamic_cast<SCH_LINE*>( selection.Front() );

        if( wire )
        {
            SEG seg( wire->GetStartPoint(), wire->GetEndPoint() );
            VECTOR2I nearest = seg.NearestPoint( getViewControls()->GetCursorPosition() );
            getViewControls()->SetCrossHairCursorPosition( nearest, false );
            getViewControls()->WarpMouseCursor( getViewControls()->GetCursorPosition(), true );
        }
    }

    switch( type )
    {
    case SCH_NO_CONNECT_T:
        previewItem = new SCH_NO_CONNECT( cursorPos );
        previewItem->SetParent( screen );
        description = _( "Add No Connect Flag" );
        allowRepeat = true;
        break;

    case SCH_JUNCTION_T:
        previewItem = new SCH_JUNCTION( cursorPos );
        previewItem->SetParent( screen );
        description = _( "Add Junction" );
        break;

    case SCH_BUS_WIRE_ENTRY_T:
        previewItem = new SCH_BUS_WIRE_ENTRY( cursorPos );
        previewItem->SetParent( screen );
        description = _( "Add Wire to Bus Entry" );
        allowRepeat = true;
        break;

    default:
        wxASSERT_MSG( false, "Unknown item type in SCH_DRAWING_TOOLS::SingleClickPlace" );
        return 0;
    }

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    cursorPos = aEvent.HasPosition() ? aEvent.Position() : controls->GetMousePosition();

    TOOL_EVENT         originalEvent = aEvent;          // This can change out from under us when the event loop runs
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto setCursor =
            [&]()
            {
                m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::PLACE );
            };

    Activate();

    // Must be done after Activate() so that it gets set into the correct context
    getViewControls()->ShowCursor( true );

    // Set initial cursor
    setCursor();

    m_view->ClearPreview();
    m_view->AddToPreview( previewItem->Clone() );

    // Prime the pump
    if( aEvent.HasPosition() && type != SCH_SHEET_PIN_T )
        m_toolMgr->PrimeTool( aEvent.Position() );
    else
        m_toolMgr->PostAction( ACTIONS::refreshPreview );

    // Main loop: keep receiving events
    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = evt->IsPrime() ? evt->Position() : controls->GetMousePosition();
        cursorPos = grid.ResolveSnap( cursorPos, grid.GetItemGrid( previewItem ), nullptr ).position;
        controls->ForceCursorPosition( true, cursorPos );

        if( evt->IsCancelInteractive() )
        {
            break;
        }
        else if( evt->IsActivate() )
        {
            if( evt->IsMoveTool() )
            {
                // Make sure we come back after the move tool runs
                frame()->PushTool( originalEvent );
            }

            break;
        }
        else if( evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick ) )
        {
            if( SCH_ITEM* existingItem = screen->GetItem( cursorPos, 0, type ) )
            {
                // No connects can be "toggled"/removed by clicking on them again
                // It helps with not having to fight pin selection ambiguity
                if( type == SCH_NO_CONNECT_T )
                {
                    SCH_COMMIT commit( m_toolMgr );
                    commit.Removed( existingItem, screen );
                    m_frame->RemoveFromScreen( existingItem, screen );
                    commit.Push( _( "Remove No Connect Flag" ) );
                }
            }
            else
            {
                if( type == SCH_JUNCTION_T )
                {
                    if( !screen->IsExplicitJunctionAllowed( cursorPos ) )
                    {
                        m_frame->ShowInfoBarError( _( "Junction location contains no joinable wires and/or pins." ) );
                        loggedInfoBarError = true;
                        continue;
                    }
                    else if( loggedInfoBarError )
                    {
                        m_frame->GetInfoBar()->Dismiss();
                    }
                }

                if( type == SCH_JUNCTION_T )
                {
                    SCH_COMMIT commit( m_toolMgr );
                    SCH_LINE_WIRE_BUS_TOOL* lwbTool = m_toolMgr->GetTool<SCH_LINE_WIRE_BUS_TOOL>();
                    lwbTool->AddJunction( &commit, screen, cursorPos );

                    m_frame->Schematic().CleanUp( &commit );

                    commit.Push( description );
                }
                else
                {
                    SCH_ITEM* newItem = static_cast<SCH_ITEM*>( previewItem->Clone() );
                    const_cast<KIID&>( newItem->m_Uuid ) = KIID();
                    newItem->SetPosition( cursorPos );
                    newItem->SetFlags( IS_NEW );
                    m_frame->AddToScreen( newItem, screen );

                    if( allowRepeat )
                        m_frame->SaveCopyForRepeatItem( newItem );

                    SCH_COMMIT commit( m_toolMgr );
                    commit.Added( newItem, screen );

                    m_frame->Schematic().CleanUp( &commit );

                    commit.Push( description );
                }
            }

            if( evt->IsDblClick( BUT_LEFT ) || type == SCH_SHEET_PIN_T )  // Finish tool.
                break;
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            m_menu->ShowContextMenu( m_selectionTool->GetSelection() );
        }
        else if( evt->IsAction( &ACTIONS::refreshPreview ) || evt->IsMotion() )
        {
            previewItem->SetPosition( cursorPos );
            m_view->ClearPreview();
            m_view->AddToPreview( previewItem->Clone() );
            m_frame->SetMsgPanel( previewItem );
        }
        else if( evt->Category() == TC_COMMAND )
        {
            if( ( type == SCH_BUS_WIRE_ENTRY_T ) && (   evt->IsAction( &SCH_ACTIONS::rotateCW )
                                                     || evt->IsAction( &SCH_ACTIONS::rotateCCW )
                                                     || evt->IsAction( &SCH_ACTIONS::mirrorV )
                                                     || evt->IsAction( &SCH_ACTIONS::mirrorH ) ) )
            {
                SCH_BUS_ENTRY_BASE* busItem = static_cast<SCH_BUS_ENTRY_BASE*>( previewItem );

                if( evt->IsAction( &SCH_ACTIONS::rotateCW ) )
                {
                    busItem->Rotate( busItem->GetPosition(), false );
                }
                else if( evt->IsAction( &SCH_ACTIONS::rotateCCW ) )
                {
                    busItem->Rotate( busItem->GetPosition(), true );
                }
                else if( evt->IsAction( &SCH_ACTIONS::mirrorV ) )
                {
                    busItem->MirrorVertically( busItem->GetPosition().y );
                }
                else if( evt->IsAction( &SCH_ACTIONS::mirrorH ) )
                {
                    busItem->MirrorHorizontally( busItem->GetPosition().x );
                }

                m_view->ClearPreview();
                m_view->AddToPreview( previewItem->Clone() );
            }
            else if( evt->IsAction( &SCH_ACTIONS::properties ) )
            {
                switch( type )
                {
                case SCH_BUS_WIRE_ENTRY_T:
                {
                    std::deque<SCH_ITEM*> strokeItems;
                    strokeItems.push_back( previewItem );

                    DIALOG_WIRE_BUS_PROPERTIES dlg( m_frame, strokeItems );

                    RunMainStack(
                            [&]()
                            {
                                dlg.ShowModal();
                            } );

                    break;
                }

                case SCH_JUNCTION_T:
                {
                    std::deque<SCH_JUNCTION*> junctions;
                    junctions.push_back( static_cast<SCH_JUNCTION*>( previewItem ) );

                    DIALOG_JUNCTION_PROPS dlg( m_frame, junctions );

                    RunMainStack(
                            [&]()
                            {
                                dlg.ShowModal();
                            } );

                    break;
                }

                default:
                    // Do nothing
                    break;
                }

                m_view->ClearPreview();
                m_view->AddToPreview( previewItem->Clone() );
            }
            else
            {
                evt->SetPassEvent();
            }
        }
        else
        {
            evt->SetPassEvent();
        }
    }

    delete previewItem;
    m_view->ClearPreview();

    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );
    controls->ForceCursorPosition( false );

    return 0;
}


SCH_LINE* SCH_DRAWING_TOOLS::findWire( const VECTOR2I& aPosition )
{
    for( SCH_ITEM* item : m_frame->GetScreen()->Items().Overlapping( SCH_LINE_T, aPosition ) )
    {
        SCH_LINE* line = static_cast<SCH_LINE*>( item );

        if( line->GetEditFlags() & STRUCT_DELETED )
            continue;

        if( line->IsWire() )
            return line;
    }

    return nullptr;
}


wxString SCH_DRAWING_TOOLS::findWireLabelDriverName( SCH_LINE* aWire )
{
    wxASSERT( aWire->IsWire() );

    SCH_SHEET_PATH sheetPath = m_frame->GetCurrentSheet();

    if( SCH_CONNECTION* wireConnection = aWire->Connection( &sheetPath ) )
    {
        SCH_ITEM* wireDriver = wireConnection->Driver();

        if( wireDriver && wireDriver->IsType( { SCH_LABEL_T, SCH_GLOBAL_LABEL_T } ) )
            return wireConnection->LocalName();
    }

    return wxEmptyString;
}


bool SCH_DRAWING_TOOLS::createNewLabel( const VECTOR2I& aPosition, int aType,
                                        std::list<std::unique_ptr<SCH_LABEL_BASE>>& aLabelList )
{
    SCHEMATIC*          schematic = getModel<SCHEMATIC>();
    SCHEMATIC_SETTINGS& settings = schematic->Settings();
    SCH_LABEL_BASE*     labelItem = nullptr;
    SCH_GLOBALLABEL*    globalLabel = nullptr;
    wxString            netName;

    // 辅助函数：如果点击的导线连在某个引脚上，自动继承该引脚名
    auto findConnectedPinName = [&]( SCH_LINE* aWire ) -> wxString
    {
        if( !aWire )
            return wxEmptyString;

        const SCH_SHEET_PATH& sheetPath = m_frame->GetCurrentSheet();

        for( EDA_ITEM* symItem : m_frame->GetScreen()->Items().OfType( SCH_SYMBOL_T ) )
        {
            SCH_SYMBOL* sym = static_cast<SCH_SYMBOL*>( symItem );

            for( SCH_PIN* pin : sym->GetPins( &sheetPath ) )
            {
                if( pin->GetPosition() == aWire->GetStartPoint() || pin->GetPosition() == aWire->GetEndPoint() )
                {
                    wxString pName = pin->GetName();

                    if( pName.IsEmpty() || pName == wxS( "~" ) )
                        pName = wxS( "NET_" ) + pin->GetNumber();
                    else
                    {
                        pName.Replace( wxS( "~{" ), wxS( "" ) );
                        pName.Replace( wxS( "}" ), wxS( "" ) );
                        pName.Replace( wxS( "~" ), wxS( "" ) );
                        pName.Replace( wxS( " " ), wxS( "_" ) );
                    }

                    return EscapeString( pName, CTX_NETNAME );
                }
            }
        }

        return wxEmptyString;
    };

    switch( aType )
    {
    case LAYER_LOCLABEL:
        labelItem = new SCH_LABEL( aPosition );

        if( SCH_LINE* wire = findWire( aPosition ) )
        {
            netName = findWireLabelDriverName( wire );

            if( netName.IsEmpty() )
                netName = findConnectedPinName( wire );
        }

        // 🌟 嘉立创风格：不弹复杂属性框，默认赋予网络名（后续双击即可直接改名）
        if( netName.IsEmpty() )
            netName = wxS( "NET" );

        break;

    case LAYER_NETCLASS_REFS:
        labelItem = new SCH_DIRECTIVE_LABEL( aPosition );
        labelItem->SetShape( m_lastNetClassFlagShape );
        labelItem->GetFields().emplace_back( labelItem, FIELD_T::USER, wxT( "Netclass" ) );
        labelItem->GetFields().emplace_back( labelItem, FIELD_T::USER, wxT( "Component Class" ) );
        labelItem->GetFields().back().SetItalic( true );
        labelItem->GetFields().back().SetVisible( true );
        break;

    case LAYER_HIERLABEL:
        labelItem = new SCH_HIERLABEL( aPosition );
        labelItem->SetShape( m_lastGlobalLabelShape );
        labelItem->SetAutoRotateOnPlacement( m_lastAutoLabelRotateOnPlacement );
        break;

    case LAYER_GLOBLABEL:
        globalLabel = new SCH_GLOBALLABEL( aPosition );
        globalLabel->SetShape( m_lastGlobalLabelShape );
        globalLabel->GetField( FIELD_T::INTERSHEET_REFS )->SetVisible( settings.m_IntersheetRefsShow );
        globalLabel->SetAutoRotateOnPlacement( m_lastAutoLabelRotateOnPlacement );
        labelItem = globalLabel;

        if( SCH_LINE* wire = findWire( aPosition ) )
        {
            netName = findWireLabelDriverName( wire );

            if( netName.IsEmpty() )
                netName = findConnectedPinName( wire );
        }

        if( netName.IsEmpty() )
            netName = wxS( "NET" );

        break;

    default:
        wxFAIL_MSG( "SCH_DRAWING_TOOLS::createNewLabel() unknown label type" );
        return false;
    }

    labelItem->SetParent( m_frame->GetScreen() );
    labelItem->SetTextSize( VECTOR2I( settings.m_DefaultTextSize, settings.m_DefaultTextSize ) );

    if( aType != LAYER_NETCLASS_REFS )
    {
        labelItem->SetBold( m_lastTextBold );
        labelItem->SetItalic( m_lastTextItalic );
    }

    labelItem->SetSpinStyle( m_lastTextOrientation );
    labelItem->SetFlags( IS_NEW | IS_MOVING );

    if( !netName.IsEmpty() )
    {
        labelItem->SetText( netName );
    }
    else
    {
        DIALOG_LABEL_PROPERTIES dlg( m_frame, labelItem, true );

        dlg.SetLabelList( &aLabelList );

        if( dlg.ShowQuasiModal() != wxID_OK )
        {
            dlg.GetFieldsGridTable()->DetachFields();
            delete labelItem;
            return false;
        }
    }

    if( aType != LAYER_NETCLASS_REFS )
    {
        m_lastTextBold = labelItem->IsBold();
        m_lastTextItalic = labelItem->IsItalic();
    }

    m_lastTextOrientation = labelItem->GetSpinStyle();

    if( aType == LAYER_GLOBLABEL || aType == LAYER_HIERLABEL )
    {
        m_lastGlobalLabelShape = labelItem->GetShape();
        m_lastAutoLabelRotateOnPlacement = labelItem->AutoRotateOnPlacement();
    }
    else if( aType == LAYER_NETCLASS_REFS )
    {
        m_lastNetClassFlagShape = labelItem->GetShape();
    }

    if( aLabelList.empty() )
        aLabelList.push_back( std::unique_ptr<SCH_LABEL_BASE>( labelItem ) );
    else
        delete labelItem;

    return true;
}


SCH_TEXT* SCH_DRAWING_TOOLS::createNewText( const VECTOR2I& aPosition )
{
    SCHEMATIC*          schematic = getModel<SCHEMATIC>();
    SCHEMATIC_SETTINGS& settings = schematic->Settings();
    SCH_TEXT*           textItem = nullptr;

    textItem = new SCH_TEXT( aPosition );
    textItem->SetParent( schematic );
    textItem->SetTextSize( VECTOR2I( settings.m_DefaultTextSize, settings.m_DefaultTextSize ) );
    // Must be after SetTextSize()
    textItem->SetBold( m_lastTextBold );
    textItem->SetItalic( m_lastTextItalic );
    textItem->SetHorizJustify( m_lastTextHJustify );
    textItem->SetVertJustify( m_lastTextVJustify );
    textItem->SetTextAngle( m_lastTextAngle );
    textItem->SetFlags( IS_NEW | IS_MOVING );

    DIALOG_TEXT_PROPERTIES dlg( m_frame, textItem );

    // QuasiModal required for syntax help and Scintilla auto-complete
    if( dlg.ShowQuasiModal() != wxID_OK )
    {
        delete textItem;
        return nullptr;
    }

    m_lastTextBold = textItem->IsBold();
    m_lastTextItalic = textItem->IsItalic();
    m_lastTextHJustify = textItem->GetHorizJustify();
    m_lastTextVJustify = textItem->GetVertJustify();
    m_lastTextAngle = textItem->GetTextAngle();
    return textItem;
}


SCH_SHEET_PIN* SCH_DRAWING_TOOLS::createNewSheetPin( SCH_SHEET* aSheet, const VECTOR2I& aPosition )
{
    SCHEMATIC_SETTINGS& settings = aSheet->Schematic()->Settings();
    SCH_SHEET_PIN*      pin = new SCH_SHEET_PIN( aSheet );

    pin->SetFlags( IS_NEW | IS_MOVING );
    pin->SetText( std::to_string( aSheet->GetPins().size() + 1 ) );
    pin->SetTextSize( VECTOR2I( settings.m_DefaultTextSize, settings.m_DefaultTextSize ) );
    pin->SetPosition( aPosition );
    pin->ClearSelected();

    m_lastSheetPinType = pin->GetShape();

    return pin;
}


SCH_SHEET_PIN* SCH_DRAWING_TOOLS::createNewSheetPinFromLabel( SCH_SHEET*      aSheet,
                                                              const VECTOR2I& aPosition,
                                                              SCH_HIERLABEL*  aLabel )
{
    auto pin = createNewSheetPin( aSheet, aPosition );
    pin->SetText( aLabel->GetText() );
    pin->SetShape( aLabel->GetShape() );
    return pin;
}


int SCH_DRAWING_TOOLS::TwoClickPlace( const TOOL_EVENT& aEvent )
{
    SCH_ITEM*             item = nullptr;
    SCH_LINE*             pinExtendWire = nullptr; // 🌟 点击引脚末端时的自动延长线
    VECTOR2I              pinExtendOrigin;         // 🌟 引脚末端起点坐标
    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    EE_GRID_HELPER        grid( m_toolMgr );
    bool                  ignorePrimePosition = false;
    COMMON_SETTINGS*      common_settings = Pgm().GetCommonSettings();
    SCH_SHEET*            sheet = nullptr;
    wxString              description;

    std::list<std::unique_ptr<SCH_LABEL_BASE>> itemsToPlace;

    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    bool isText        = aEvent.IsAction( &SCH_ACTIONS::placeSchematicText );
    bool isGlobalLabel = aEvent.IsAction( &SCH_ACTIONS::placeGlobalLabel );
    bool isHierLabel   = aEvent.IsAction( &SCH_ACTIONS::placeHierLabel );
    bool isClassLabel  = aEvent.IsAction( &SCH_ACTIONS::placeClassLabel );
    bool isNetLabel    = aEvent.IsAction( &SCH_ACTIONS::placeLabel );
    bool isSheetPin    = aEvent.IsAction( &SCH_ACTIONS::placeSheetPin );

    GRID_HELPER_GRIDS snapGrid = isText ? GRID_TEXT : GRID_CONNECTABLE;

    if( isSheetPin )
        sheet = dynamic_cast<SCH_SHEET*>( m_selectionTool->GetSelection().Front() );

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    TOOL_EVENT         originalEvent = aEvent;
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto setCursor =
            [&]()
            {
                if( item )
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::PLACE );
                else if( isText )
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::TEXT );
                else if( isGlobalLabel )
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::LABEL_GLOBAL );
                else if( isNetLabel || isClassLabel )
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::LABEL_NET );
                else if( isHierLabel )
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::LABEL_HIER );
                else
                    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::PENCIL );
            };

    auto updatePreview =
            [&]()
            {
                m_view->ClearPreview();

                if( pinExtendWire && !pinExtendWire->IsNull() )
                    m_view->AddToPreview( pinExtendWire->Clone() );

                m_view->AddToPreview( item, false );
                item->RunOnChildren( [&]( SCH_ITEM* aChild )
                                     {
                                         m_view->AddToPreview( aChild, false );
                                     },
                                     RECURSE_MODE::NO_RECURSE );
                m_frame->SetMsgPanel( item );
            };

    auto cleanup =
            [&]()
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );
                m_view->ClearPreview();
                delete pinExtendWire;
                pinExtendWire = nullptr;
                delete item;
                item = nullptr;

                while( !itemsToPlace.empty() )
                    itemsToPlace.erase( itemsToPlace.begin() );
            };

    auto prepItemForPlacement =
            [&]( SCH_ITEM* aItem, const VECTOR2I& aCursorPos )
            {
                item->SetPosition( aCursorPos );
                item->SetFlags( IS_NEW | IS_MOVING );
                item->AutoplaceFields( nullptr, AUTOPLACE_AUTO );

                updatePreview();
                m_selectionTool->ClearSelection( true );
                m_selectionTool->AddItemToSel( item );
                m_toolMgr->PostAction( ACTIONS::refreshPreview );

                setCursor();
            };

    // 查找鼠标点击位置处的元器件引脚 (SCH_PIN)
    auto findPinAt =
            [&]( const VECTOR2I& aPos ) -> SCH_PIN*
            {
                const SCH_SHEET_PATH& sheetPath = m_frame->GetCurrentSheet();

                for( EDA_ITEM* symItem : m_frame->GetScreen()->Items().OfType( SCH_SYMBOL_T ) )
                {
                    SCH_SYMBOL* sym = static_cast<SCH_SYMBOL*>( symItem );

                    for( SCH_PIN* pin : sym->GetPins( &sheetPath ) )
                    {
                        if( pin->GetPosition() == aPos )
                            return pin;
                    }
                }

                return nullptr;
            };

    // 查找鼠标点击位置处是否已有标签（用于支持双击直接改名）
    auto findLabelAt =
            [&]( const VECTOR2I& aPos ) -> SCH_LABEL_BASE*
            {
                for( SCH_ITEM* it : m_frame->GetScreen()->Items().Overlapping( aPos ) )
                {
                    if( it->IsType( { SCH_LABEL_T, SCH_GLOBAL_LABEL_T, SCH_HIER_LABEL_T } ) )
                        return static_cast<SCH_LABEL_BASE*>( it );
                }
                return nullptr;
            };

    // 🌟 辅助函数：计算延长线终点与内缩 1 格 (50mil) 的标签挂载点，确保导线最外端始终保留小圆圈！
    auto calcWireAndLabelPos =
            [&]( const VECTOR2I& aOrigin, const VECTOR2I& aCursor, VECTOR2I& aOutWireEnd,
                 VECTOR2I& aOutLabelPos, SPIN_STYLE& aOutSpin )
            {
                const int step  = schIUScale.MilsToIU( 50 );
                VECTOR2I  delta = aCursor - aOrigin;

                if( std::abs( delta.x ) >= std::abs( delta.y ) )
                {
                    int dx = delta.x;
                    // 若拉出距离不足 2 格，自动补足到 2 格 (100mil)，给导线末端留出独立悬空点
                    if( dx != 0 && std::abs( dx ) < step * 2 )
                        dx = ( dx > 0 ) ? step * 2 : -step * 2;

                    aOutWireEnd  = VECTOR2I( aOrigin.x + dx, aOrigin.y );
                    aOutLabelPos = aOutWireEnd;

                    if( std::abs( dx ) >= step * 2 )
                        aOutLabelPos.x = aOutWireEnd.x - ( dx > 0 ? step : -step );

                    // 🌟 关键修正：往右拉线(dx>0)时文字向左延伸(LEFT)，往左拉线(dx<0)时文字向右延伸(RIGHT)，
                    // 让文字始终处于导线中间，绝不遮挡最外端的线头小圆圈！
                    aOutSpin = ( dx >= 0 ) ? SPIN_STYLE::LEFT : SPIN_STYLE::RIGHT;
                }
                else
                {
                    int dy = delta.y;
                    if( dy != 0 && std::abs( dy ) < step * 2 )
                        dy = ( dy > 0 ) ? step * 2 : -step * 2;

                    aOutWireEnd  = VECTOR2I( aOrigin.x, aOrigin.y + dy );
                    aOutLabelPos = aOutWireEnd;

                    if( std::abs( dy ) >= step * 2 )
                        aOutLabelPos.y = aOutWireEnd.y - ( dy > 0 ? step : -step );

                    aOutSpin = ( dy >= 0 ) ? SPIN_STYLE::BOTTOM : SPIN_STYLE::UP;
                }
            };

    // 将当前正在拖动的延长线+标签落盘提交
    auto commitCurrentPlacement =
            [&]( SCH_COMMIT& aCommit )
            {
                if( !item )
                    return;

                if( pinExtendWire )
                {
                    if( !pinExtendWire->IsNull() )
                    {
                        pinExtendWire->ClearFlags( IS_NEW | IS_MOVING );
                        m_frame->AddToScreen( pinExtendWire, m_frame->GetScreen() );
                        aCommit.Added( pinExtendWire, m_frame->GetScreen() );
                    }
                    else
                    {
                        delete pinExtendWire;
                    }

                    pinExtendWire = nullptr;
                }

                item->ClearFlags( IS_MOVING );

                if( item->IsConnectable() && !isNetLabel && !isGlobalLabel )
                    m_frame->AutoRotateItem( m_frame->GetScreen(), item );

                if( isSheetPin && sheet )
                {
                    aCommit.Modify( sheet, m_frame->GetScreen() );
                    sheet->AddPin( (SCH_SHEET_PIN*) item );
                }
                else
                {
                    m_frame->SaveCopyForRepeatItem( item );
                    m_frame->AddToScreen( item, m_frame->GetScreen() );
                    aCommit.Added( item, m_frame->GetScreen() );
                }

                item->AutoplaceFields( m_frame->GetScreen(), AUTOPLACE_AUTO );
                m_frame->Schematic().CleanUp( &aCommit );
                aCommit.Push( description );
                m_view->ClearPreview();
                item = nullptr;
            };

    Activate();
    controls->ShowCursor( true );
    setCursor();

    if( aEvent.HasPosition() && !isNetLabel && !isGlobalLabel )
    {
        m_toolMgr->PrimeTool( aEvent.Position() );
    }
    else if( common_settings->m_Input.immediate_actions && !aEvent.IsReactivate()
               && ( isText || isHierLabel || isClassLabel ) )
    {
        m_toolMgr->PrimeTool( { 0, 0 } );
        ignorePrimePosition = true;
    }

    SCH_COMMIT commit( m_toolMgr );

    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        VECTOR2I cursorPos = controls->GetMousePosition();
        cursorPos = grid.ResolveSnap( cursorPos, snapGrid, item ).position;
        controls->ForceCursorPosition( true, cursorPos );

        bool isSyntheticClick = item && evt->IsActivate() && evt->HasPosition() && evt->Matches( aEvent );

        if( evt->IsCancelInteractive() || evt->IsAction( &ACTIONS::undo ) )
        {
            m_frame->GetInfoBar()->Dismiss();

            if( item )
                cleanup();
            else
                break;
        }
        else if( evt->IsActivate() && !isSyntheticClick )
        {
            if( item && evt->IsMoveTool() )
            {
                evt->SetPassEvent( false );
                continue;
            }

            if( item )
            {
                m_frame->ShowInfoBarMsg( _( "Press <ESC> to cancel item creation." ) );
                evt->SetPassEvent( false );
                continue;
            }

            if( evt->IsPointEditor() )
                continue;

            if( evt->IsMoveTool() )
                frame()->PushTool( originalEvent );

            break;
        }
        // 🌟 蓝兔智营优化：如果在标签工具下双击已放置的标签，直接弹出属性窗修改标签名称（如改为 bbb），防止截断导线！
        else if( !item && ( evt->IsDblClick( BUT_LEFT ) || evt->IsAction( &ACTIONS::cursorDblClick ) ) )
        {
            if( SCH_LABEL_BASE* existingLabel = findLabelAt( cursorPos ) )
            {
                m_selectionTool->ClearSelection( true );
                m_selectionTool->AddItemToSel( existingLabel );
                m_toolMgr->RunAction( SCH_ACTIONS::properties );
                continue;
            }
        }
        else if( evt->IsClick( BUT_LEFT ) || isSyntheticClick || evt->IsAction( &ACTIONS::cursorClick ) )
        {
        PLACE_NEXT:
            if( !item )
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );

                // 🌟 核心修复：仅当引脚末端【还没有连接任何导线】(`findWire( cursorPos ) == nullptr`) 时，
                // 才开启“拉出延长线+标签”模式；如果引脚已经有导线（如图2），直接走下方分支把标签贴在原导线上，绝不断线！
                if( ( isNetLabel || isGlobalLabel ) && findPinAt( cursorPos ) != nullptr && findWire( cursorPos ) == nullptr )
                {
                    SCH_PIN* hitPin = findPinAt( cursorPos );
                    VECTOR2I pinPos = hitPin->GetPosition();

                    wxString autoNetName = hitPin->GetName();

                    if( autoNetName.IsEmpty() || autoNetName == wxS( "~" ) )
                        autoNetName = wxS( "NET_" ) + hitPin->GetNumber();
                    else
                    {
                        autoNetName.Replace( wxS( "~{" ), wxS( "" ) );
                        autoNetName.Replace( wxS( "}" ), wxS( "" ) );
                        autoNetName.Replace( wxS( "~" ), wxS( "" ) );
                        autoNetName.Replace( wxS( " " ), wxS( "_" ) );
                    }

                    autoNetName = EscapeString( autoNetName, CTX_NETNAME );

                    if( autoNetName.IsEmpty() )
                        autoNetName = wxS( "NET" );

                    SCHEMATIC*          schematic = getModel<SCHEMATIC>();
                    SCHEMATIC_SETTINGS& settings  = schematic->Settings();
                    SCH_LABEL_BASE*     labelItem = nullptr;

                    if( isGlobalLabel )
                    {
                        SCH_GLOBALLABEL* gLabel = new SCH_GLOBALLABEL( pinPos, autoNetName );
                        gLabel->SetShape( m_lastGlobalLabelShape );
                        gLabel->GetField( FIELD_T::INTERSHEET_REFS )->SetVisible( settings.m_IntersheetRefsShow );
                        gLabel->SetAutoRotateOnPlacement( m_lastAutoLabelRotateOnPlacement );
                        labelItem = gLabel;
                    }
                    else
                    {
                        labelItem = new SCH_LABEL( pinPos, autoNetName );
                    }

                    labelItem->SetParent( m_frame->GetScreen() );
                    labelItem->SetTextSize( VECTOR2I( settings.m_DefaultTextSize, settings.m_DefaultTextSize ) );
                    labelItem->SetBold( m_lastTextBold );
                    labelItem->SetItalic( m_lastTextItalic );
                    labelItem->SetSpinStyle( m_lastTextOrientation );
                    labelItem->SetFlags( IS_NEW | IS_MOVING );

                    pinExtendOrigin = pinPos;
                    pinExtendWire = new SCH_LINE( pinPos, LAYER_WIRE );
                    pinExtendWire->SetParent( &m_frame->Schematic() );
                    pinExtendWire->SetStartPoint( pinPos );
                    pinExtendWire->SetEndPoint( pinPos );
                    pinExtendWire->SetFlags( IS_NEW | IS_MOVING );

                    item = labelItem;
                    description = _( "Add Label" );
                    prepItemForPlacement( item, pinPos );
                    continue;
                }

                if( isText )
                {
                    item = createNewText( cursorPos );
                    description = _( "Add Text" );
                }
                else if( isHierLabel )
                {
                    if( m_dialogSyncSheetPin && m_dialogSyncSheetPin->GetPlacementTemplate() )
                    {
                        auto pin = static_cast<SCH_HIERLABEL*>( m_dialogSyncSheetPin->GetPlacementTemplate() );
                        SCH_HIERLABEL* label = new SCH_HIERLABEL( cursorPos );
                        SCHEMATIC*     schematic = getModel<SCHEMATIC>();
                        label->SetText( pin->GetText() );
                        label->SetShape( pin->GetShape() );
                        label->SetAutoRotateOnPlacement( m_lastAutoLabelRotateOnPlacement );
                        label->SetParent( schematic );
                        label->SetBold( m_lastTextBold );
                        label->SetItalic( m_lastTextItalic );
                        label->SetSpinStyle( m_lastTextOrientation );
                        label->SetTextSize( VECTOR2I( schematic->Settings().m_DefaultTextSize,
                                                      schematic->Settings().m_DefaultTextSize ) );
                        label->SetFlags( IS_NEW | IS_MOVING );
                        itemsToPlace.push_back( std::unique_ptr<SCH_LABEL_BASE>( label ) );
                    }
                    else
                    {
                        createNewLabel( cursorPos, LAYER_HIERLABEL, itemsToPlace );
                    }

                    description = _( "Add Hierarchical Label" );
                }
                else if( isNetLabel )
                {
                    createNewLabel( cursorPos, LAYER_LOCLABEL, itemsToPlace );
                    description = _( "Add Label" );
                }
                else if( isGlobalLabel )
                {
                    createNewLabel( cursorPos, LAYER_GLOBLABEL, itemsToPlace );
                    description = _( "Add Label" );
                }
                else if( isClassLabel )
                {
                    createNewLabel( cursorPos, LAYER_NETCLASS_REFS, itemsToPlace );
                    description = _( "Add Label" );
                }
                else if( isSheetPin )
                {
                    EDA_ITEM* i = nullptr;

                    if( !sheet && m_selectionTool->SelectPoint( cursorPos, { SCH_SHEET_T }, &i ) )
                        sheet = dynamic_cast<SCH_SHEET*>( i );

                    if( !sheet )
                    {
                        m_statusPopup = std::make_unique<STATUS_TEXT_POPUP>( m_frame );
                        m_statusPopup->SetText( _( "Click over a sheet." ) );
                        m_statusPopup->Move( KIPLATFORM::UI::GetMousePosition() + wxPoint( 20, 20 ) );
                        m_statusPopup->PopupFor( 2000 );
                        item = nullptr;
                    }
                    else
                    {
                        if( m_dialogSyncSheetPin && m_dialogSyncSheetPin->GetPlacementTemplate() )
                        {
                            item = createNewSheetPinFromLabel( sheet, cursorPos,
                                                               m_dialogSyncSheetPin->GetPlacementTemplate() );
                        }
                        else
                        {
                            SCH_HIERLABEL* label = importHierLabel( sheet );

                            if( !label )
                            {
                                m_statusPopup = std::make_unique<STATUS_TEXT_POPUP>( m_frame );
                                m_statusPopup->SetText( _( "No new hierarchical labels found." ) );
                                m_statusPopup->Move( KIPLATFORM::UI::GetMousePosition() + wxPoint( 20, 20 ) );
                                m_statusPopup->PopupFor( 2000 );
                                item = nullptr;
                                break;
                            }

                            item = createNewSheetPinFromLabel( sheet, cursorPos, label );
                        }
                    }

                    description = _( "Add Sheet Pin" );
                }

                if( evt->IsPrime() && !ignorePrimePosition )
                {
                    cursorPos = grid.Align( evt->Position() );
                    getViewControls()->WarpMouseCursor( cursorPos, true );
                }
                else
                {
                    getViewControls()->PinCursorInsideNonAutoscrollArea( true );
                    cursorPos = getViewControls()->GetMousePosition();
                    cursorPos = grid.ResolveSnap( cursorPos, snapGrid, item ).position;
                }

                if( !itemsToPlace.empty() )
                {
                    item = itemsToPlace.front().release();
                    itemsToPlace.pop_front();
                }

                if( item )
                {
                    VECTOR2I placePos = cursorPos;

                    // 🌟 如果用户直接点在已有导线的最末端打标签，自动将标签向导线内部偏移 1 格(50mil)，
                    // 防止标签锚点覆盖导线末端导致末端小圆圈消失！
                    if( ( isNetLabel || isGlobalLabel ) )
                    {
                        if( SCH_LINE* w = findWire( cursorPos ) )
                        {
                            const int step = schIUScale.MilsToIU( 50 );
                            if( cursorPos == w->GetStartPoint() || cursorPos == w->GetEndPoint() )
                            {
                                VECTOR2I otherEnd = ( cursorPos == w->GetStartPoint() ) ? w->GetEndPoint() : w->GetStartPoint();
                                VECTOR2I diff     = otherEnd - cursorPos;
                                if( diff.y == 0 && std::abs( diff.x ) >= step * 2 )
                                    placePos.x += ( diff.x > 0 ? step : -step );
                                else if( diff.x == 0 && std::abs( diff.y ) >= step * 2 )
                                    placePos.y += ( diff.y > 0 ? step : -step );
                            }
                        }
                    }

                    prepItemForPlacement( item, placePos );

                    if( ( isNetLabel || isGlobalLabel ) && !evt->IsPrime() )
                    {
                        commitCurrentPlacement( commit );
                        continue;
                    }
                }

                if( m_frame->GetMoveWarpsCursor() )
                    controls->SetCursorPosition( cursorPos, false );

                m_toolMgr->PostAction( ACTIONS::refreshPreview );
            }
            else // 第二次点击：完成延长线与标签的放置
            {
                if( pinExtendWire )
                {
                    VECTOR2I   extEnd, labelPos;
                    SPIN_STYLE spin = m_lastTextOrientation;
                    calcWireAndLabelPos( pinExtendOrigin, cursorPos, extEnd, labelPos, spin );

                    pinExtendWire->SetEndPoint( extEnd );
                    item->SetPosition( labelPos );

                    if( SCH_LABEL_BASE* lbl = dynamic_cast<SCH_LABEL_BASE*>( item ) )
                        lbl->SetSpinStyle( spin );
                }

                commitCurrentPlacement( commit );

                if( m_dialogSyncSheetPin && m_dialogSyncSheetPin->GetPlacementTemplate() )
                {
                    if( m_dialogSyncSheetPin->CanPlaceMore() )
                    {
                        item = nullptr;
                        goto PLACE_NEXT;
                    }

                    m_toolMgr->RunAction( ACTIONS::selectionClear );
                    m_dialogSyncSheetPin->Show( true );
                    break;
                }

                if( isSheetPin && sheet )
                {
                    SCH_HIERLABEL* label = importHierLabel( sheet );

                    if( !label )
                    {
                        m_statusPopup = std::make_unique<STATUS_TEXT_POPUP>( m_frame );
                        m_statusPopup->SetText( _( "No new hierarchical labels found." ) );
                        m_statusPopup->Move( KIPLATFORM::UI::GetMousePosition() + wxPoint( 20, 20 ) );
                        m_statusPopup->PopupFor( 2000 );
                        break;
                    }

                    item = createNewSheetPinFromLabel( sheet, cursorPos, label );
                }
                else if( !itemsToPlace.empty() )
                {
                    item = itemsToPlace.front().release();
                    itemsToPlace.pop_front();
                    prepItemForPlacement( item, cursorPos );
                }
            }
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            if( item )
            {
                if( pinExtendWire && !pinExtendWire->IsNull() )
                {
                    commitCurrentPlacement( commit );
                }
                else
                {
                    cleanup();
                }
            }
            else
            {
                break;
            }
        }
        else if( item && evt->IsSelectionEvent() )
        {
            SCH_SELECTION& selection = m_selectionTool->GetSelection();

            if( selection.GetSize() == 1 )
            {
                item = (SCH_ITEM*) selection.Front();
                updatePreview();
            }
            else
            {
                item = nullptr;
            }
        }
        else if( evt->IsAction( &ACTIONS::increment ) )
        {
            if( evt->HasParameter() )
                m_toolMgr->RunSynchronousAction( ACTIONS::increment, &commit, evt->Parameter<ACTIONS::INCREMENT>() );
            else
                m_toolMgr->RunSynchronousAction( ACTIONS::increment, &commit, ACTIONS::INCREMENT { 1, 0 } );
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                 || evt->IsAction( &SCH_ACTIONS::repeatDrawItem )
                 || evt->IsAction( &ACTIONS::paste ) )
        {
            if( item )
            {
                wxBell();
                continue;
            }

            evt->SetPassEvent();
            break;
        }
        else if( item && ( evt->IsAction( &ACTIONS::refreshPreview ) || evt->IsMotion() ) )
        {
            m_view->ClearPreview();

            // 🌟 拖动延长线时：标签锚点自动内缩 1 格，导线最外端始终露出来保持悬空小圆圈！
            if( pinExtendWire )
            {
                VECTOR2I   extEnd, labelPos;
                SPIN_STYLE spin = m_lastTextOrientation;
                calcWireAndLabelPos( pinExtendOrigin, cursorPos, extEnd, labelPos, spin );

                pinExtendWire->SetEndPoint( extEnd );
                item->SetPosition( labelPos );

                if( SCH_LABEL_BASE* lbl = dynamic_cast<SCH_LABEL_BASE*>( item ) )
                    lbl->SetSpinStyle( spin );

                if( !pinExtendWire->IsNull() )
                    m_view->AddToPreview( pinExtendWire->Clone() );
            }
            else
            {
                item->CalcEdit( cursorPos );
            }

            m_view->AddToPreview( item->Clone() );
            m_frame->SetMsgPanel( item );
        }
        else if( item && evt->IsAction( &ACTIONS::doDelete ) )
        {
            cleanup();
        }
        else if( evt->IsAction( &ACTIONS::redo ) )
        {
            wxBell();
        }
        else if( item && (    evt->IsAction( &SCH_ACTIONS::toDLabel )
                           || evt->IsAction( &SCH_ACTIONS::toGLabel )
                           || evt->IsAction( &SCH_ACTIONS::toHLabel )
                           || evt->IsAction( &SCH_ACTIONS::toLabel )
                           || evt->IsAction( &SCH_ACTIONS::toText )
                           || evt->IsAction( &SCH_ACTIONS::toTextBox ) ) )
        {
            wxBell();
        }
        else if( item && (    evt->IsAction( &SCH_ACTIONS::properties )
                           || evt->IsAction( &SCH_ACTIONS::autoplaceFields )
                           || evt->IsAction( &SCH_ACTIONS::rotateCW )
                           || evt->IsAction( &SCH_ACTIONS::rotateCCW )
                           || evt->IsAction( &SCH_ACTIONS::mirrorV )
                           || evt->IsAction( &SCH_ACTIONS::mirrorH ) ) )
        {
            m_toolMgr->PostAction( ACTIONS::refreshPreview );
            evt->SetPassEvent();
        }
        else
        {
            evt->SetPassEvent();
        }

        controls->SetAutoPan( item != nullptr );
        controls->CaptureCursor( item != nullptr );
    }

    controls->SetAutoPan( false );
    controls->CaptureCursor( false );
    controls->ForceCursorPosition( false );
    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );

    if( m_dialogSyncSheetPin && m_dialogSyncSheetPin->CanPlaceMore() )
    {
        m_dialogSyncSheetPin->EndPlacement();
        m_dialogSyncSheetPin->Show( true );
    }

    return 0;
}


int SCH_DRAWING_TOOLS::DrawRuleArea( const TOOL_EVENT& aEvent )
{
    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );
    SCOPED_DRAW_MODE scopedDrawMode( m_mode, MODE::RULE_AREA );

    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    EE_GRID_HELPER        grid( m_toolMgr );
    VECTOR2I              cursorPos;

    RULE_AREA_CREATE_HELPER ruleAreaTool( *getView(), m_frame, m_toolMgr );
    POLYGON_GEOM_MANAGER    polyGeomMgr( ruleAreaTool );
    bool                    started = false;

    // We might be running as the same shape in another co-routine.  Make sure that one
    // gets whacked.
    m_toolMgr->DeactivateTool();

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    TOOL_EVENT         originalEvent = aEvent;          // This can change out from under us when the event loop runs
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto setCursor =
            [&]()
            {
                m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::PENCIL );
            };

    auto cleanup =
            [&]()
            {
                polyGeomMgr.Reset();
                started = false;
                getViewControls()->SetAutoPan( false );
                getViewControls()->CaptureCursor( false );
                m_toolMgr->RunAction( ACTIONS::selectionClear );
            };

    Activate();

    // Must be done after Activate() so that it gets set into the correct context
    getViewControls()->ShowCursor( true );
    //m_controls->ForceCursorPosition( false );

    // Set initial cursor
    setCursor();

    if( aEvent.HasPosition() )
        m_toolMgr->PrimeTool( aEvent.Position() );

    // Main loop: keep receiving events
    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();

        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_CONNECTABLE );
        controls->ForceCursorPosition( true, cursorPos );

        polyGeomMgr.SetLeaderMode( m_frame->eeconfig()->m_Drawing.line_mode == LINE_MODE_FREE ? LEADER_MODE::DIRECT
                                                                                                : LEADER_MODE::DEG45 );

        if( evt->IsCancelInteractive() )
        {
            if( started )
            {
                cleanup();
            }
            else
            {
                // We've handled the cancel event.  Don't cancel other tools
                evt->SetPassEvent( false );
                break;
            }
        }
        else if( evt->IsActivate() )
        {
            if( started )
                cleanup();

            if( evt->IsPointEditor() )
            {
                // don't exit (the point editor runs in the background)
                continue;
            }

            if( evt->IsMoveTool() )
            {
                // Make sure we come back after the move tool runs
                frame()->PushTool( originalEvent );
            }

            break;
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            if( !started )
                m_toolMgr->VetoContextMenuMouseWarp();

            m_menu->ShowContextMenu( m_selectionTool->GetSelection() );
        }
        // events that lock in nodes
        else if(   evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick )
                || evt->IsAction( &SCH_ACTIONS::closeOutline ) )
        {
            // Check if it is double click / closing line (so we have to finish the zone)
            const bool endPolygon = evt->IsDblClick( BUT_LEFT )
                                    || evt->IsAction( &ACTIONS::cursorDblClick )
                                    || evt->IsAction( &SCH_ACTIONS::closeOutline )
                                    || polyGeomMgr.NewPointClosesOutline( cursorPos );

            if( endPolygon )
            {
                polyGeomMgr.SetFinished();
                polyGeomMgr.Reset();

                started = false;
                getViewControls()->SetAutoPan( false );
                getViewControls()->CaptureCursor( false );
            }
            // adding a corner
            else if( polyGeomMgr.AddPoint( cursorPos ) )
            {
                if( !started )
                {
                    started = true;

                    getViewControls()->SetAutoPan( true );
                    getViewControls()->CaptureCursor( true );
                }
            }
        }
        else if( started && (  evt->IsAction( &ACTIONS::deleteLastPoint )
                             || evt->IsAction( &ACTIONS::doDelete )
                             || evt->IsAction( &ACTIONS::undo ) ) )
        {
            if( std::optional<VECTOR2I> last = polyGeomMgr.DeleteLastCorner() )
            {
                cursorPos = last.value();
                getViewControls()->WarpMouseCursor( cursorPos, true );
                getViewControls()->ForceCursorPosition( true, cursorPos );
                polyGeomMgr.SetCursorPosition( cursorPos );
            }
            else
            {
                cleanup();
            }
        }
        else if( started && ( evt->IsMotion() || evt->IsDrag( BUT_LEFT ) ) )
        {
            polyGeomMgr.SetCursorPosition( cursorPos );
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                || evt->IsAction( &SCH_ACTIONS::repeatDrawItem )
                || evt->IsAction( &ACTIONS::paste ) )
        {
            if( started )
            {
                wxBell();
                continue;
            }

            // Exit.  The duplicate/repeat/paste will run in its own loop.
            evt->SetPassEvent();
            break;
        }
        else
        {
            evt->SetPassEvent();
        }

    } // end while

    getViewControls()->SetAutoPan( false );
    getViewControls()->CaptureCursor( false );
    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );
    return 0;
}


int SCH_DRAWING_TOOLS::DrawTable( const TOOL_EVENT& aEvent )
{
    SCHEMATIC* schematic = getModel<SCHEMATIC>();
    SCH_TABLE* table = nullptr;

    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    EE_GRID_HELPER        grid( m_toolMgr );
    VECTOR2I              cursorPos;

    // We might be running as the same shape in another co-routine.  Make sure that one
    // gets whacked.
    m_toolMgr->DeactivateTool();

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    TOOL_EVENT         originalEvent = aEvent;          // This can change out from under us when the event loop runs
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto setCursor =
            [&]()
            {
                m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::PENCIL );
            };

    auto cleanup =
            [&] ()
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );
                m_view->ClearPreview();
                delete table;
                table = nullptr;
            };

    Activate();

    // Must be done after Activate() so that it gets set into the correct context
    getViewControls()->ShowCursor( true );

    // Set initial cursor
    setCursor();

    if( aEvent.HasPosition() )
        m_toolMgr->PrimeTool( aEvent.Position() );

    // Main loop: keep receiving events
    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_GRAPHICS );
        controls->ForceCursorPosition( true, cursorPos );

        // The tool hotkey is interpreted as a click when drawing
        bool isSyntheticClick = table && evt->IsActivate() && evt->HasPosition() && evt->Matches( aEvent );

        if( evt->IsCancelInteractive() || ( table && evt->IsAction( &ACTIONS::undo ) ) )
        {
            if( table )
                cleanup();
            else
                break;
        }
        else if( evt->IsActivate() && !isSyntheticClick )
        {
            if( table && evt->IsMoveTool() )
            {
                // we're already drawing our own item; ignore the move tool
                evt->SetPassEvent( false );
                continue;
            }

            if( table )
                cleanup();

            if( evt->IsPointEditor() )
            {
                // don't exit (the point editor runs in the background)
                continue;
            }

            if( evt->IsMoveTool() )
            {
                // Make sure we come back after the move tool runs
                frame()->PushTool( originalEvent );
            }

            break;
        }
        else if( !table && (   evt->IsClick( BUT_LEFT )
                            || evt->IsAction( &ACTIONS::cursorClick ) ) )
        {
            m_toolMgr->RunAction( ACTIONS::selectionClear );

            table = new SCH_TABLE( 0 );
            table->SetColCount( 1 );

            SCH_TABLECELL* tableCell = new SCH_TABLECELL();
            int defaultTextSize = schematic->Settings().m_DefaultTextSize;

            tableCell->SetTextSize( VECTOR2I( defaultTextSize, defaultTextSize ) );
            table->AddCell( tableCell );

            table->SetParent( schematic );
            table->SetFlags( IS_NEW );
            table->SetPosition( cursorPos );

            m_view->ClearPreview();
            m_view->AddToPreview( table->Clone() );
        }
        else if( table && (   evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                           || isSyntheticClick
                           || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick )
                           || evt->IsAction( &SCH_ACTIONS::finishInteractive ) ) )
        {
            table->ClearEditFlags();
            table->SetFlags( IS_NEW );
            table->Normalize();

            DIALOG_TABLE_PROPERTIES dlg( m_frame, table );

            // QuasiModal required for Scintilla auto-complete
            if( dlg.ShowQuasiModal() == wxID_OK )
            {
                SCH_COMMIT commit( m_toolMgr );
                commit.Add( table, m_frame->GetScreen() );
                commit.Push( _( "Draw Table" ) );

                m_selectionTool->AddItemToSel( table );
                m_toolMgr->PostAction( ACTIONS::activatePointEditor );
            }
            else
            {
                delete table;
            }

            table = nullptr;
            m_view->ClearPreview();
        }
        else if( table && ( evt->IsAction( &ACTIONS::refreshPreview ) || evt->IsMotion() ) )
        {
            VECTOR2I gridSize = grid.GetGridSize( grid.GetItemGrid( table ) );
            int      fontSize = schematic->Settings().m_DefaultTextSize;
            VECTOR2I origin( table->GetPosition() );
            VECTOR2I requestedSize( cursorPos - origin );

            int colCount = std::max( 1, requestedSize.x / ( fontSize * 15 ) );
            int rowCount = std::max( 1, requestedSize.y / ( fontSize * 2  ) );

            VECTOR2I cellSize( std::max( gridSize.x * 5, requestedSize.x / colCount ),
                               std::max( gridSize.y * 2, requestedSize.y / rowCount ) );

            cellSize.x = KiROUND( (double) cellSize.x / gridSize.x ) * gridSize.x;
            cellSize.y = KiROUND( (double) cellSize.y / gridSize.y ) * gridSize.y;

            table->ClearCells();
            table->SetColCount( colCount );

            for( int col = 0; col < colCount; ++col )
                table->SetColWidth( col, cellSize.x );

            for( int row = 0; row < rowCount; ++row )
            {
                table->SetRowHeight( row, cellSize.y );

                for( int col = 0; col < colCount; ++col )
                {
                    SCH_TABLECELL* cell = new SCH_TABLECELL();
                    int defaultTextSize = schematic->Settings().m_DefaultTextSize;

                    cell->SetTextSize( VECTOR2I( defaultTextSize, defaultTextSize ) );
                    cell->SetPosition( origin + VECTOR2I( col * cellSize.x, row * cellSize.y ) );
                    cell->SetEnd( cell->GetPosition() + cellSize );
                    table->AddCell( cell );
                }
            }

            m_view->ClearPreview();
            m_view->AddToPreview( table->Clone() );
            m_frame->SetMsgPanel( table );
        }
        else if( evt->IsDblClick( BUT_LEFT ) && !table )
        {
            m_toolMgr->RunAction( SCH_ACTIONS::properties );
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            // Warp after context menu only if dragging...
            if( !table )
                m_toolMgr->VetoContextMenuMouseWarp();

            m_menu->ShowContextMenu( m_selectionTool->GetSelection() );
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                || evt->IsAction( &SCH_ACTIONS::repeatDrawItem )
                || evt->IsAction( &ACTIONS::paste ) )
        {
            if( table )
            {
                wxBell();
                continue;
            }

            // Exit.  The duplicate/repeat/paste will run in its own loop.
            evt->SetPassEvent();
            break;
        }
        else if( table && evt->IsAction( &ACTIONS::redo ) )
        {
            wxBell();
        }
        else
        {
            evt->SetPassEvent();
        }

        // Enable autopanning and cursor capture only when there is a shape being drawn
        getViewControls()->SetAutoPan( table != nullptr );
        getViewControls()->CaptureCursor( table != nullptr );
    }

    getViewControls()->SetAutoPan( false );
    getViewControls()->CaptureCursor( false );
    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );
    return 0;
}


int SCH_DRAWING_TOOLS::DrawSheet( const TOOL_EVENT& aEvent )
{
    bool isDrawSheetCopy = aEvent.IsAction( &SCH_ACTIONS::drawSheetFromFile );
    bool isDrawSheetFromDesignBlock = aEvent.IsAction( &SCH_ACTIONS::drawSheetFromDesignBlock );

    std::unique_ptr<DESIGN_BLOCK> designBlock;

    SCH_SHEET* sheet = nullptr;
    wxString   filename;
    SCH_GROUP* sheetGroup = nullptr;

    if( isDrawSheetCopy )
    {
        wxString* ptr = aEvent.Parameter<wxString*>();
        wxCHECK( ptr, 0 );

        // We own the string if we're importing a sheet
        filename = *ptr;
        delete ptr;
    }
    else if( isDrawSheetFromDesignBlock )
    {
        designBlock.reset( aEvent.Parameter<DESIGN_BLOCK*>() );
        wxCHECK( designBlock, 0 );
        filename = designBlock->GetSchematicFile();
    }

    if( ( isDrawSheetCopy || isDrawSheetFromDesignBlock ) && !wxFileExists( filename ) )
    {
        wxMessageBox( wxString::Format( _( "File '%s' does not exist." ), filename ) );
        return 0;
    }

    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    EESCHEMA_SETTINGS*    cfg = m_frame->eeconfig();
    SCHEMATIC_SETTINGS&   schSettings = m_frame->Schematic().Settings();
    KIGFX::VIEW_CONTROLS* controls = getViewControls();
    EE_GRID_HELPER        grid( m_toolMgr );
    VECTOR2I              cursorPos;
    bool                  startedWithDrag = false;   // Track if initial sheet placement started with a drag

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    TOOL_EVENT         originalEvent = aEvent;          // This can change out from under us when the event loop runs
    SCOPED_TOOL_PUSHER raii( m_frame, originalEvent );

    auto setCursor =
            [&]()
            {
                m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::PENCIL );
            };

    auto cleanup =
            [&] ()
            {
                m_toolMgr->RunAction( ACTIONS::selectionClear );
                m_view->ClearPreview();
                delete sheet;
                sheet = nullptr;
            };

    Activate();

    // Must be done after Activate() so that it gets set into the correct context
    getViewControls()->ShowCursor( true );

    // Set initial cursor
    setCursor();

    if( aEvent.HasPosition() && !( isDrawSheetCopy || isDrawSheetFromDesignBlock ) )
        m_toolMgr->PrimeTool( aEvent.Position() );

    // Main loop: keep receiving events
    while( TOOL_EVENT* evt = Wait() )
    {
        setCursor();
        grid.SetSnap( !evt->Modifier( MD_SHIFT ) );
        grid.SetUseGrid( getView()->GetGAL()->GetGridSnapping() && !evt->DisableGridSnapping() );

        cursorPos = grid.Align( controls->GetMousePosition(), GRID_HELPER_GRIDS::GRID_GRAPHICS );
        controls->ForceCursorPosition( true, cursorPos );

        // The tool hotkey is interpreted as a click when drawing
        bool isSyntheticClick = sheet && evt->IsActivate() && evt->HasPosition()
                                && evt->Matches( aEvent );

        if( evt->IsCancelInteractive() || ( sheet && evt->IsAction( &ACTIONS::undo ) ) )
        {
            m_frame->GetInfoBar()->Dismiss();

            if( sheet )
                cleanup();
            else
                break;
        }
        else if( evt->IsActivate() && !isSyntheticClick )
        {
            if( sheet && evt->IsMoveTool() )
            {
                // we're already drawing our own item; ignore the move tool
                evt->SetPassEvent( false );
                continue;
            }

            if( sheet )
            {
                m_frame->ShowInfoBarMsg( _( "Press <ESC> to cancel sheet creation." ) );
                evt->SetPassEvent( false );
                continue;
            }

            if( evt->IsPointEditor() )
            {
                // don't exit (the point editor runs in the background)
                continue;
            }

            if( evt->IsMoveTool() )
            {
                // Make sure we come back after the move tool runs
                frame()->PushTool( originalEvent );
            }

            break;
        }
        else if( !sheet && (   evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                            || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick )
                            || evt->IsDrag( BUT_LEFT ) ) )
        {
            SCH_SELECTION& selection = m_selectionTool->GetSelection();

            if( selection.Size() == 1
                    && selection.Front()->Type() == SCH_SHEET_T
                    && selection.Front()->GetBoundingBox().Contains( cursorPos ) )
            {
                if( evt->IsClick( BUT_LEFT ) || evt->IsAction( &ACTIONS::cursorClick ) )
                {
                    // sheet already selected
                    continue;
                }
                else if( evt->IsDblClick( BUT_LEFT ) || evt->IsAction( &ACTIONS::cursorDblClick ) )
                {
                    m_toolMgr->PostAction( SCH_ACTIONS::enterSheet );
                    break;
                }
            }

            m_toolMgr->RunAction( ACTIONS::selectionClear );

            VECTOR2I sheetPos = evt->IsDrag( BUT_LEFT )
                                            ? grid.Align( evt->DragOrigin(), GRID_HELPER_GRIDS::GRID_GRAPHICS )
                                            : cursorPos;

            // Remember whether this sheet was initiated with a drag so we can treat mouse-up as
            // the terminating (second) click.
            startedWithDrag = evt->IsDrag( BUT_LEFT );

            sheet = new SCH_SHEET( m_frame->GetCurrentSheet().Last(), sheetPos );
            sheet->SetScreen( nullptr );

            wxString ext = wxString( "." ) + FILEEXT::KiCadSchematicFileExtension;

            if( isDrawSheetCopy )
            {
                wxFileName fn( filename );

                sheet->GetField( FIELD_T::SHEET_NAME )->SetText( fn.GetName() );
                sheet->GetField( FIELD_T::SHEET_FILENAME )->SetText( fn.GetName() + ext );
            }
            else if( isDrawSheetFromDesignBlock )
            {
                wxString   sn = UniqueSheetName( m_frame->GetScreen(), designBlock->GetLibId().GetLibItemName() );
                wxFileName fn( filename );

                sheet->GetField( FIELD_T::SHEET_NAME )->SetText( sn );
                sheet->GetField( FIELD_T::SHEET_FILENAME )->SetText( fn.GetName() + ext );

                std::vector<SCH_FIELD>& sheetFields = sheet->GetFields();

                // Copy default fields into the sheet
                for( const auto& [fieldName, fieldValue] : designBlock->GetFields() )
                {
                    sheetFields.emplace_back( sheet, FIELD_T::USER, fieldName );
                    sheetFields.back().SetText( fieldValue );
                    sheetFields.back().SetVisible( false );
                }
            }
            else
            {
                sheet->GetField( FIELD_T::SHEET_NAME )->SetText( wxT( "Untitled Sheet" ) );
                sheet->GetField( FIELD_T::SHEET_FILENAME )->SetText( wxT( "untitled" ) + ext );
            }

            sheet->SetFlags( IS_NEW | IS_MOVING );
            sheet->SetBorderWidth( schIUScale.MilsToIU( cfg->m_Drawing.default_line_thickness ) );
            sheet->SetBorderColor( cfg->m_Drawing.default_sheet_border_color );
            sheet->SetBackgroundColor( cfg->m_Drawing.default_sheet_background_color );
            sizeSheet( sheet, cursorPos );

            SCH_SHEET_LIST hierarchy = m_frame->Schematic().Hierarchy();
            SCH_SHEET_PATH instance = m_frame->GetCurrentSheet();
            instance.push_back( sheet );
            wxString pageNumber = hierarchy.GetNextPageNumber();
            instance.SetPageNumber( pageNumber );

            m_view->ClearPreview();
            m_view->AddToPreview( sheet->Clone() );
        }
        else if( sheet && (   evt->IsClick( BUT_LEFT ) || evt->IsDblClick( BUT_LEFT )
                           || isSyntheticClick
                           || evt->IsAction( &ACTIONS::cursorClick ) || evt->IsAction( &ACTIONS::cursorDblClick )
                           || evt->IsAction( &ACTIONS::finishInteractive )
                           || ( startedWithDrag && evt->IsMouseUp( BUT_LEFT ) ) ) )
        {
            getViewControls()->SetAutoPan( false );
            getViewControls()->CaptureCursor( false );

            if( m_frame->EditSheetProperties( sheet, &m_frame->GetCurrentSheet(), nullptr, nullptr, nullptr,
                                              &filename ) )
            {
                m_view->ClearPreview();

                sheet->AutoplaceFields( m_frame->GetScreen(), AUTOPLACE_AUTO );

                // Use the commit we were provided or make our own
                SCH_COMMIT  tempCommit = SCH_COMMIT( m_toolMgr );
                SCH_COMMIT& c = evt->Commit() ? *( (SCH_COMMIT*) evt->Commit() ) : tempCommit;

                // We need to manually add the sheet to the screen otherwise annotation will not be able to find
                // the sheet and its symbols to annotate.
                m_frame->AddToScreen( sheet );
                c.Added( sheet, m_frame->GetScreen() );

                // Refresh the hierarchy so the new sheet and its symbols are found during annotation.
                // The cached hierarchy was built before this sheet was added.
                m_frame->Schematic().RefreshHierarchy();

                bool annotateNonPowerSymbols = cfg->m_AnnotatePanel.automatic
                                               && !( ( isDrawSheetCopy || isDrawSheetFromDesignBlock )
                                                     && cfg->m_DesignBlockChooserPanel.keep_annotations );
                bool annotatePowerSymbols = isDrawSheetFromDesignBlock;

                if( annotateNonPowerSymbols || annotatePowerSymbols )
                {
                    // Annotation will remove this from selection, but we add it back later
                    m_selectionTool->AddItemToSel( sheet );

                    NULL_REPORTER reporter;

                    if( annotateNonPowerSymbols )
                    {
                        m_frame->AnnotateSymbols( &c, ANNOTATE_SELECTION,
                                                  (ANNOTATE_ORDER_T) schSettings.m_AnnotateSortOrder,
                                                  (ANNOTATE_ALGO_T) schSettings.m_AnnotateMethod, true, /* recursive */
                                                  schSettings.m_AnnotateStartNum, true,                 /* reset */
                                                  false,                                                /* regroup */
                                                  false,                                                /* repair */
                                                  reporter, SYMBOL_FILTER_NON_POWER );
                    }

                    if( annotatePowerSymbols )
                    {
                        m_selectionTool->AddItemToSel( sheet );

                        m_frame->AnnotateSymbols( &c, ANNOTATE_SELECTION,
                                                  (ANNOTATE_ORDER_T) schSettings.m_AnnotateSortOrder,
                                                  (ANNOTATE_ALGO_T) schSettings.m_AnnotateMethod, true, /* recursive */
                                                  schSettings.m_AnnotateStartNum, true,                 /* reset */
                                                  false,                                                /* regroup */
                                                  false,                                                /* repair */
                                                  reporter, SYMBOL_FILTER_POWER );
                    }
                }

                if( isDrawSheetFromDesignBlock && cfg->m_DesignBlockChooserPanel.place_as_group )
                {
                    SCH_SCREEN* screen = m_frame->GetScreen();

                    sheetGroup = new SCH_GROUP( screen );
                    sheetGroup->SetName( UniqueGroupName( screen, designBlock->GetLibId().GetLibItemName() ) );
                    sheetGroup->SetDesignBlockLibId( designBlock->GetLibId() );
                    c.Add( sheetGroup, screen );
                    c.Modify( sheet, screen, RECURSE_MODE::NO_RECURSE );
                    sheetGroup->AddItem( sheet );
                }

                c.Push( isDrawSheetCopy ? "Import Sheet Copy" : "Draw Sheet" );

                if( sheetGroup )
                    m_selectionTool->AddItemToSel( sheetGroup );
                else
                    m_selectionTool->AddItemToSel( sheet );

                if( ( isDrawSheetCopy || isDrawSheetFromDesignBlock )
                    && !cfg->m_DesignBlockChooserPanel.repeated_placement )
                {
                    break;
                }
            }
            else
            {
                m_view->ClearPreview();
                delete sheet;
            }

            sheet = nullptr;
        }
        else if( evt->IsAction( &ACTIONS::duplicate )
                || evt->IsAction( &SCH_ACTIONS::repeatDrawItem )
                || evt->IsAction( &ACTIONS::paste ) )
        {
            if( sheet )
            {
                wxBell();
                continue;
            }

            // Exit.  The duplicate/repeat/paste will run in its own loop.
            evt->SetPassEvent();
            break;
        }
        else if( sheet
                    && ( evt->IsAction( &ACTIONS::refreshPreview ) || evt->IsMotion() || evt->IsDrag( BUT_LEFT ) ) )
        {
            sizeSheet( sheet, cursorPos );
            m_view->ClearPreview();
            m_view->AddToPreview( sheet->Clone() );
            m_frame->SetMsgPanel( sheet );
        }
        else if( evt->IsClick( BUT_RIGHT ) )
        {
            // Warp after context menu only if dragging...
            if( !sheet )
                m_toolMgr->VetoContextMenuMouseWarp();

            m_menu->ShowContextMenu( m_selectionTool->GetSelection() );
        }
        else if( sheet && evt->IsAction( &ACTIONS::redo ) )
        {
            wxBell();
        }
        else
        {
            evt->SetPassEvent();
        }

        // Enable autopanning and cursor capture only when there is a sheet to be placed
        getViewControls()->SetAutoPan( sheet != nullptr );
        getViewControls()->CaptureCursor( sheet != nullptr );
    }

    getViewControls()->SetAutoPan( false );
    getViewControls()->CaptureCursor( false );
    m_frame->GetCanvas()->SetCurrentCursor( KICURSOR::ARROW );

    return 0;
}


void SCH_DRAWING_TOOLS::sizeSheet( SCH_SHEET* aSheet, const VECTOR2I& aPos )
{
    VECTOR2I pos = aSheet->GetPosition();
    VECTOR2I size = aPos - pos;

    size.x = std::max( size.x, schIUScale.MilsToIU( MIN_SHEET_WIDTH ) );
    size.y = std::max( size.y, schIUScale.MilsToIU( MIN_SHEET_HEIGHT ) );

    VECTOR2I grid = m_frame->GetNearestGridPosition( pos + size );
    aSheet->Resize( VECTOR2I( grid.x - pos.x, grid.y - pos.y ) );
}


int SCH_DRAWING_TOOLS::doSyncSheetsPins( std::list<SCH_SHEET_PATH> sheetPaths, SCH_SHEET* aInitialSheet )
{
    if( !sheetPaths.size() )
        return 0;

    m_dialogSyncSheetPin = std::make_unique<DIALOG_SYNC_SHEET_PINS>(
            m_frame, std::move( sheetPaths ),
            std::make_shared<SHEET_SYNCHRONIZATION_AGENT>(
                    [&]( EDA_ITEM* aItem, SCH_SHEET_PATH aPath,
                         SHEET_SYNCHRONIZATION_AGENT::MODIFICATION const& aModify )
                    {
                        SCH_COMMIT commit( m_toolMgr );

                        if( auto pin = dynamic_cast<SCH_SHEET_PIN*>( aItem ) )
                        {
                            commit.Modify( pin->GetParent(), aPath.LastScreen() );
                            aModify();
                            commit.Push( _( "Modify sheet pin" ) );
                        }
                        else
                        {
                            commit.Modify( aItem, aPath.LastScreen() );
                            aModify();
                            commit.Push( _( "Modify schematic item" ) );
                        }

                        updateItem( aItem, true );
                        m_frame->OnModify();
                    },
                    [&]( EDA_ITEM* aItem, SCH_SHEET_PATH aPath )
                    {
                        m_frame->GetToolManager()->RunAction<SCH_SHEET_PATH*>( SCH_ACTIONS::changeSheet, &aPath );
                        SCH_SELECTION_TOOL* selectionTool = m_toolMgr->GetTool<SCH_SELECTION_TOOL>();
                        selectionTool->UnbrightenItem( aItem );
                        selectionTool->AddItemToSel( aItem, true );
                        m_toolMgr->RunAction( ACTIONS::doDelete );
                    },
                    [&]( SCH_SHEET* aItem, SCH_SHEET_PATH aPath,
                         SHEET_SYNCHRONIZATION_AGENT::SHEET_SYNCHRONIZATION_PLACEMENT aOp,
                         std::set<EDA_ITEM*> aTemplates )
                    {
                        switch( aOp )
                        {
                        case SHEET_SYNCHRONIZATION_AGENT::PLACE_HIERLABEL:
                        {
                            SCH_SHEET* sheet = static_cast<SCH_SHEET*>( aItem );
                            m_dialogSyncSheetPin->Hide();
                            m_dialogSyncSheetPin->PreparePlacementTemplate(
                                    sheet, DIALOG_SYNC_SHEET_PINS::PlaceItemKind::HIERLABEL, aTemplates );
                            m_frame->GetToolManager()->RunAction<SCH_SHEET_PATH*>( SCH_ACTIONS::changeSheet, &aPath );
                            m_toolMgr->RunAction( SCH_ACTIONS::placeHierLabel );
                            break;
                        }
                        case SHEET_SYNCHRONIZATION_AGENT::PLACE_SHEET_PIN:
                        {
                            SCH_SHEET* sheet = static_cast<SCH_SHEET*>( aItem );
                            m_dialogSyncSheetPin->Hide();
                            m_dialogSyncSheetPin->PreparePlacementTemplate(
                                    sheet, DIALOG_SYNC_SHEET_PINS::PlaceItemKind::SHEET_PIN, aTemplates );
                            m_frame->GetToolManager()->RunAction<SCH_SHEET_PATH*>( SCH_ACTIONS::changeSheet, &aPath );
                            m_toolMgr->GetTool<SCH_SELECTION_TOOL>()->SyncSelection( {}, nullptr, { sheet } );
                            m_toolMgr->RunAction( SCH_ACTIONS::placeSheetPin );
                            break;
                        }
                        }
                    },
                    m_toolMgr, m_frame ),
            aInitialSheet );
    m_dialogSyncSheetPin->Show( true );
    return 0;
}


int SCH_DRAWING_TOOLS::SyncSheetsPins( const TOOL_EVENT& aEvent )
{
    SCH_SHEET* sheet = dynamic_cast<SCH_SHEET*>( m_selectionTool->GetSelection().Front() );

    if( !sheet )
    {
        VECTOR2I cursorPos =  getViewControls()->GetMousePosition();

        if( EDA_ITEM* i = nullptr; static_cast<void>(m_selectionTool->SelectPoint( cursorPos, { SCH_SHEET_T }, &i ) ) , i != nullptr )
        {
            sheet = dynamic_cast<SCH_SHEET*>( i );
        }
    }

    if ( sheet )
    {
        SCH_SHEET_PATH current = m_frame->GetCurrentSheet();
        current.push_back( sheet );
        return doSyncSheetsPins( { current } );
    }

    return 0;
}


int SCH_DRAWING_TOOLS::AutoPlaceAllSheetPins( const TOOL_EVENT& aEvent )
{
    if( m_inDrawingTool )
        return 0;

    REENTRANCY_GUARD guard( &m_inDrawingTool );

    SCH_SHEET* sheet = dynamic_cast<SCH_SHEET*>( m_selectionTool->GetSelection().Front() );

    if( !sheet )
        return 0;

    std::vector<SCH_HIERLABEL*> labels = importHierLabels( sheet );

    if( labels.empty() )
    {
        SCOPED_TOOL_PUSHER raii( m_frame, aEvent );

        m_statusPopup = std::make_unique<STATUS_TEXT_POPUP>( m_frame );
        m_statusPopup->SetText( _( "No new hierarchical labels found." ) );
        m_statusPopup->Move( KIPLATFORM::UI::GetMousePosition() + wxPoint( 20, 20 ) );
        m_statusPopup->PopupFor( 2000 );
        m_toolMgr->RunAction( ACTIONS::selectionClear );
        m_view->ClearPreview();
        return 0;
    }

    m_toolMgr->RunAction( ACTIONS::selectionClear );

    SCH_COMMIT commit( m_toolMgr );
    commit.Modify( sheet, m_frame->GetScreen() );

    // Vertical pitch big enough to keep pin text from touching, snapped to grid.
    const int grid = schIUScale.MilsToIU( 50 );
    int       textSize = sheet->Schematic()->Settings().m_DefaultTextSize;
    int       pitch = std::max( KiROUND( textSize * 2.0 ), schIUScale.MilsToIU( 100 ) );
    pitch = KiROUND( (double) pitch / grid ) * grid;

    const int margin = pitch;
    int       leftX = sheet->GetPosition().x;
    int       rightX = sheet->GetPosition().x + sheet->GetSize().x;
    int       topY = sheet->GetPosition().y;

    // Stack new pins below whatever is already on each edge, without moving it.
    int leftY = topY + margin - pitch;
    int rightY = topY + margin - pitch;

    for( SCH_SHEET_PIN* pin : sheet->GetPins() )
    {
        if( pin->GetSide() == SHEET_SIDE::RIGHT )
            rightY = std::max( rightY, pin->GetPosition().y );
        else if( pin->GetSide() == SHEET_SIDE::LEFT )
            leftY = std::max( leftY, pin->GetPosition().y );
    }

    // New pins: outputs on the right edge, everything else on the left.
    std::vector<SCH_HIERLABEL*> leftLabels;
    std::vector<SCH_HIERLABEL*> rightLabels;

    for( SCH_HIERLABEL* label : labels )
    {
        if( label->GetShape() == LABEL_FLAG_SHAPE::L_OUTPUT )
            rightLabels.push_back( label );
        else
            leftLabels.push_back( label );
    }

    auto byText =
            []( const SCH_HIERLABEL* a, const SCH_HIERLABEL* b )
            {
                return a->GetText() < b->GetText();
            };

    std::sort( leftLabels.begin(), leftLabels.end(), byText );
    std::sort( rightLabels.begin(), rightLabels.end(), byText );

    // Grow the sheet if the new pins would run past the bottom edge.
    int botLeft = leftY + (int) leftLabels.size() * pitch;
    int botRight = rightY + (int) rightLabels.size() * pitch;
    int needBot = std::max( botLeft, botRight ) + margin;

    if( needBot > topY + sheet->GetSize().y )
        sheet->SetSize( VECTOR2I( sheet->GetSize().x, needBot - topY ) );

    auto placeColumn =
            [&]( std::vector<SCH_HIERLABEL*>& aLabels, int aX, int aStartY )
            {
                int y = KiROUND( (double) aStartY / grid ) * grid;

                for( SCH_HIERLABEL* label : aLabels )
                {
                    y += pitch;

                    SCH_SHEET_PIN* pin = createNewSheetPinFromLabel( sheet, VECTOR2I( aX, y ), label );
                    pin->ClearFlags( IS_NEW | IS_MOVING );
                    sheet->AddPin( pin );
                    pin->AutoplaceFields( m_frame->GetScreen(), AUTOPLACE_AUTO );
                }
            };

    placeColumn( leftLabels, leftX, leftY );
    placeColumn( rightLabels, rightX, rightY );

    commit.Push( _( "Auto-place Sheet Pins" ) );
    return 0;
}


int SCH_DRAWING_TOOLS::SyncAllSheetsPins( const TOOL_EVENT& aEvent )
{
    static const std::function<void( std::list<SCH_SHEET_PATH>&, SCH_SCREEN*, std::set<SCH_SCREEN*>&,
                                     SCH_SHEET_PATH const& )> getSheetChildren =
            []( std::list<SCH_SHEET_PATH>& aPaths, SCH_SCREEN* aScene, std::set<SCH_SCREEN*>& aVisited,
                SCH_SHEET_PATH const& aCurPath )
            {
                if( ! aScene || aVisited.find(aScene) != aVisited.end() )
                    return ;

                std::vector<SCH_ITEM*> sheetChildren;
                aScene->GetSheets( &sheetChildren );
                aVisited.insert( aScene );

                for( SCH_ITEM* child : sheetChildren )
                {
                    SCH_SHEET_PATH cp = aCurPath;
                    SCH_SHEET* sheet = static_cast<SCH_SHEET*>( child );
                    cp.push_back( sheet );
                    aPaths.push_back( cp );
                    getSheetChildren( aPaths, sheet->GetScreen(), aVisited, cp );
                }
            };

    std::list<SCH_SHEET_PATH> sheetPaths;
    std::set<SCH_SCREEN*> visited;

    // Build sheet paths for each top-level sheet (don't include virtual root in paths)
    std::vector<SCH_SHEET*> topLevelSheets = m_frame->Schematic().GetTopLevelSheets();

    for( SCH_SHEET* topSheet : topLevelSheets )
    {
        if( topSheet && topSheet->GetScreen() )
        {
            SCH_SHEET_PATH current;
            current.push_back( topSheet );
            getSheetChildren( sheetPaths, topSheet->GetScreen(), visited, current );
        }
    }

    if( sheetPaths.size() == 0 )
    {
        m_frame->ShowInfoBarMsg( _( "No sub schematic found in the current project" ) );
        return 0;
    }

    // If a sheet is currently selected, pre-select its tab in the dialog
    SCH_SHEET* selectedSheet = dynamic_cast<SCH_SHEET*>( m_selectionTool->GetSelection().Front() );

    return doSyncSheetsPins( std::move( sheetPaths ), selectedSheet );
}

SCH_HIERLABEL* SCH_DRAWING_TOOLS::importHierLabel( SCH_SHEET* aSheet )
{
    if( !aSheet->GetScreen() )
        return nullptr;

    std::vector<SCH_HIERLABEL*> labels;

    for( EDA_ITEM* item : aSheet->GetScreen()->Items().OfType( SCH_HIER_LABEL_T ) )
    {
        SCH_HIERLABEL* label = static_cast<SCH_HIERLABEL*>( item );
        labels.push_back( label );
    }

    std::sort( labels.begin(), labels.end(),
               []( const SCH_HIERLABEL* label1, const SCH_HIERLABEL* label2 )
               {
                   return StrNumCmp( label1->GetText(), label2->GetText(), true ) < 0;
               } );

    for( SCH_HIERLABEL* label : labels )
    {
        if( !aSheet->HasPin( label->GetText() ) )
            return label;
    }

    return nullptr;
}


std::vector<SCH_HIERLABEL*> SCH_DRAWING_TOOLS::importHierLabels( SCH_SHEET* aSheet )
{
    if( !aSheet->GetScreen() )
        return {};

    std::vector<SCH_HIERLABEL*> labels;

    for( EDA_ITEM* item : aSheet->GetScreen()->Items().OfType( SCH_HIER_LABEL_T ) )
    {
        SCH_HIERLABEL* label = static_cast<SCH_HIERLABEL*>( item );

        if( !aSheet->HasPin( label->GetText() ) )
            labels.push_back( label );
    }

    return labels;
}


void SCH_DRAWING_TOOLS::setTransitions()
{
    // clang-format off
    Go( &SCH_DRAWING_TOOLS::PlaceSymbol,           SCH_ACTIONS::placeSymbol.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::PlaceSymbol,           SCH_ACTIONS::placePower.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::PlaceNextSymbolUnit,   SCH_ACTIONS::placeNextSymbolUnit.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::SingleClickPlace,      SCH_ACTIONS::placeNoConnect.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::SingleClickPlace,      SCH_ACTIONS::placeJunction.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::SingleClickPlace,      SCH_ACTIONS::placeBusWireEntry.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::TwoClickPlace,         SCH_ACTIONS::placeLabel.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::TwoClickPlace,         SCH_ACTIONS::placeClassLabel.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::TwoClickPlace,         SCH_ACTIONS::placeHierLabel.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::TwoClickPlace,         SCH_ACTIONS::placeGlobalLabel.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::DrawSheet,             SCH_ACTIONS::drawSheet.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::DrawSheet,             SCH_ACTIONS::drawSheetFromFile.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::DrawSheet,             SCH_ACTIONS::drawSheetFromDesignBlock.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::TwoClickPlace,         SCH_ACTIONS::placeSheetPin.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::ImportSheet,           SCH_ACTIONS::placeDesignBlock.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::ImportSheet,           SCH_ACTIONS::importSheet.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::TwoClickPlace,         SCH_ACTIONS::placeSchematicText.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::DrawRuleArea,          SCH_ACTIONS::drawRuleArea.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::DrawTable,             SCH_ACTIONS::drawTable.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::PlaceImage,            SCH_ACTIONS::placeImage.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::SyncSheetsPins,        SCH_ACTIONS::syncSheetPins.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::SyncAllSheetsPins,     SCH_ACTIONS::syncAllSheetsPins.MakeEvent() );
    Go( &SCH_DRAWING_TOOLS::AutoPlaceAllSheetPins, SCH_ACTIONS::autoplaceAllSheetPins.MakeEvent() );
    // clang-format on
}