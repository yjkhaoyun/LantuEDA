/*
 * LantuEDA 内置 Freerouting v2.x 渐进式无感自动布线控制器
 */

#include <autorouter/lantu_autorouter.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/checklst.h>
#include <wx/choice.h>
#include <wx/dialog.h>
#include <wx/filename.h>
#include <wx/frame.h>
#include <wx/gauge.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/stdpaths.h>
#include <wx/textctrl.h>
#include <wx/timer.h>

#include <nlohmann/json.hpp>

#include <base_units.h>
#include <board.h>
#include <board_commit.h>
#include <board_design_settings.h>
#include <class_draw_panel_gal.h>
#include <math/util.h>
#include <pcb_edit_frame.h>
#include <pcb_track.h>
#include <project/net_settings.h>
#include <specctra_import_export/specctra.h>
#include <tool/actions.h>
#include <tool/tool_manager.h>
#include <view/view.h>

#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#include <winhttp.h>
#pragma comment( lib, "winhttp.lib" )
#endif


namespace
{

constexpr int         LANTU_FR_API_PORT = 37864;
constexpr const char* LANTU_FR_PROFILE  = "11111111-1111-4111-8111-111111111111";


struct LANTU_AR_CONFIG
{
    double                       trackWidthMm = 0.25;
    double                       clearanceMm  = 0.20;
    double                       viaDiamMm    = 0.60;
    double                       viaDrillMm   = 0.30;
    int                          maxPasses    = 20;
    bool                         clearUnlockedBeforeRoute = true;
    bool                         liveProgressivePreview   = true;
    std::unordered_set<wxString> ignoredNets;
};


// ============================================================================
// 基础工具：Base64 编解码、文件读写、纯英文临时目录、引擎路径自动发现
// ============================================================================

static std::string base64Encode( const std::string& aInput )
{
    static constexpr char kTable[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve( ( ( aInput.size() + 2 ) / 3 ) * 4 );

    size_t i = 0;
    while( i < aInput.size() )
    {
        uint32_t octA = static_cast<unsigned char>( aInput[i++] );
        uint32_t octB = ( i < aInput.size() ) ? static_cast<unsigned char>( aInput[i++] ) : 0;
        uint32_t octC = ( i < aInput.size() ) ? static_cast<unsigned char>( aInput[i++] ) : 0;

        uint32_t triple = ( octA << 16 ) | ( octB << 8 ) | octC;

        out.push_back( kTable[( triple >> 18 ) & 0x3F] );
        out.push_back( kTable[( triple >> 12 ) & 0x3F] );
        out.push_back( kTable[( triple >> 6 ) & 0x3F] );
        out.push_back( kTable[triple & 0x3F] );
    }

    size_t mod = aInput.size() % 3;
    if( mod == 1 )
    {
        out[out.size() - 1] = '=';
        out[out.size() - 2] = '=';
    }
    else if( mod == 2 )
    {
        out[out.size() - 1] = '=';
    }

    return out;
}


static std::string base64Decode( const std::string& aInput )
{
    static const int kDecode[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };

    std::string out;
    out.reserve( ( aInput.size() * 3 ) / 4 );

    int val  = 0;
    int valb = -8;
    for( unsigned char c : aInput )
    {
        if( c == '=' )
            break;

        int d = kDecode[c];
        if( d == -1 )
            continue;

        val = ( val << 6 ) + d;
        valb += 6;
        if( valb >= 0 )
        {
            out.push_back( static_cast<char>( ( val >> valb ) & 0xFF ) );
            valb -= 8;
        }
    }

    return out;
}


static bool readBinaryFile( const wxString& aPath, std::string& aOutData )
{
    std::ifstream ifs( aPath.ToStdWstring(), std::ios::binary );
    if( !ifs.is_open() )
        return false;

    std::ostringstream oss;
    oss << ifs.rdbuf();
    aOutData = oss.str();
    return !aOutData.empty();
}


static bool writeBinaryFile( const wxString& aPath, const std::string& aData )
{
    std::ofstream ofs( aPath.ToStdWstring(), std::ios::binary | std::ios::trunc );
    if( !ofs.is_open() )
        return false;

    ofs.write( aData.data(), static_cast<std::streamsize>( aData.size() ) );
    return ofs.good();
}


static wxString createAsciiWorkDir()
{
    auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch() )
                         .count();

    wxString baseDir = wxS( "C:\\Users\\Public\\LantuEDA_AR" );
    if( !wxDirExists( baseDir ) && !wxFileName::Mkdir( baseDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) )
        baseDir = wxStandardPaths::Get().GetTempDir() + wxS( "\\LantuEDA_AR" );

    wxString jobDir = baseDir + wxString::Format( wxS( "\\job_%lld" ), static_cast<long long>( nowMs ) );
    wxFileName::Mkdir( jobDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
    return jobDir;
}


static wxString findFreeroutingExecutable()
{
    wxFileName exeFn( wxStandardPaths::Get().GetExecutablePath() );
    wxString   exeDir = exeFn.GetPath();

    std::vector<wxString> candidates;
    candidates.push_back( exeDir + wxS( "\\freerouting\\freerouting.exe" ) );
    candidates.push_back( exeDir + wxS( "\\..\\freerouting\\freerouting.exe" ) );
    candidates.push_back( exeDir + wxS( "\\..\\..\\..\\..\\thirdparty_bins\\freerouting\\freerouting.exe" ) );

    wxString localAppData;
    if( wxGetEnv( wxS( "LOCALAPPDATA" ), &localAppData ) && !localAppData.IsEmpty() )
        candidates.push_back( localAppData + wxS( "\\freerouting\\freerouting.exe" ) );

    candidates.push_back( wxS( "C:\\Program Files\\Freerouting\\freerouting.exe" ) );

    for( const wxString& path : candidates )
    {
        wxFileName fn( path );
        fn.Normalize( wxPATH_NORM_DOTS | wxPATH_NORM_ABSOLUTE );
        if( fn.FileExists() )
            return fn.GetFullPath();
    }

    return wxEmptyString;
}


static bool isLikelyGroundNet( const wxString& aNetName )
{
    wxString upper = aNetName.Upper().Strip( wxString::both );
    return upper == wxS( "GND" ) || upper == wxS( "AGND" ) || upper == wxS( "DGND" )
           || upper == wxS( "PGND" ) || upper == wxS( "VSS" ) || upper == wxS( "GNDA" )
           || upper == wxS( "GNDD" ) || upper.EndsWith( wxS( "/GND" ) );
}


// ============================================================================
// 本地 WinHTTP 客户端 & Freerouting 常驻后台 API 进程守护
// ============================================================================

struct HTTP_RESULT
{
    int         statusCode = 0;
    std::string body;
    std::string error;
};


#ifdef __WXMSW__
static HTTP_RESULT localApiRequest( const std::wstring& aMethod, const std::wstring& aPath,
                                    const std::string& aJsonBody = std::string(),
                                    int aTimeoutMs = 15000 )
{
    HTTP_RESULT res;

    HINTERNET hSession = ::WinHttpOpen( L"LantuEDA/1.0",
                                        WINHTTP_ACCESS_TYPE_NO_PROXY,
                                        WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0 );
    if( !hSession )
    {
        res.error = "WinHttpOpen failed";
        return res;
    }

    ::WinHttpSetTimeouts( hSession, 2500, 2500, aTimeoutMs, aTimeoutMs );

    HINTERNET hConnect = ::WinHttpConnect( hSession, L"127.0.0.1",
                                           static_cast<INTERNET_PORT>( LANTU_FR_API_PORT ), 0 );
    if( !hConnect )
    {
        ::WinHttpCloseHandle( hSession );
        res.error = "WinHttpConnect failed";
        return res;
    }

    HINTERNET hRequest = ::WinHttpOpenRequest( hConnect, aMethod.c_str(), aPath.c_str(),
                                               nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, 0 );
    if( !hRequest )
    {
        ::WinHttpCloseHandle( hConnect );
        ::WinHttpCloseHandle( hSession );
        res.error = "WinHttpOpenRequest failed";
        return res;
    }

    std::wstring headers =
            L"Content-Type: application/json\r\n"
            L"Accept: application/json\r\n"
            L"Freerouting-Profile-ID: 11111111-1111-4111-8111-111111111111\r\n"
            L"Freerouting-Environment-Host: LantuEDA/1.0\r\n";

    ::WinHttpAddRequestHeaders( hRequest, headers.c_str(), static_cast<DWORD>( headers.size() ),
                                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE );

    LPVOID bodyPtr = aJsonBody.empty() ? WINHTTP_NO_REQUEST_DATA
                                       : const_cast<char*>( aJsonBody.data() );
    DWORD  bodyLen = static_cast<DWORD>( aJsonBody.size() );

    BOOL ok = ::WinHttpSendRequest( hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                    bodyPtr, bodyLen, bodyLen, 0 );
    if( ok )
        ok = ::WinHttpReceiveResponse( hRequest, nullptr );

    if( ok )
    {
        DWORD statusCode = 0;
        DWORD statusSize = sizeof( statusCode );
        ::WinHttpQueryHeaders( hRequest,
                               WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               WINHTTP_HEADER_NAME_BY_INDEX,
                               &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX );
        res.statusCode = static_cast<int>( statusCode );

        DWORD avail = 0;
        while( ::WinHttpQueryDataAvailable( hRequest, &avail ) && avail > 0 )
        {
            std::string chunk( avail, '\0' );
            DWORD       readBytes = 0;
            if( ::WinHttpReadData( hRequest, chunk.data(), avail, &readBytes ) && readBytes > 0 )
                res.body.append( chunk.data(), readBytes );
            else
                break;
        }
    }
    else
    {
        res.error = "HTTP request failed (err=" + std::to_string( ::GetLastError() ) + ")";
    }

    ::WinHttpCloseHandle( hRequest );
    ::WinHttpCloseHandle( hConnect );
    ::WinHttpCloseHandle( hSession );
    return res;
}


class LANTU_FR_DAEMON
{
public:
    static LANTU_FR_DAEMON& Instance()
    {
        static LANTU_FR_DAEMON inst;
        return inst;
    }

    bool IsServerHealthy()
    {
        HTTP_RESULT r = localApiRequest( L"GET", L"/v1/system/status", "", 1500 );
        return r.statusCode >= 200 && r.statusCode < 300;
    }

    bool EnsureRunning( const wxString& aExePath, std::string& aOutErr )
    {
        std::lock_guard<std::mutex> lock( m_mutex );

        if( IsServerHealthy() )
            return true;

        terminateLocked();

        wxFileName   exeFn( aExePath );
        std::wstring workDir = exeFn.GetPath().ToStdWstring();
        std::wstring cmdLine =
                L"\"" + aExePath.ToStdWstring() + L"\" "
                L"--gui.enabled=false "
                L"--api_server.enabled=true "
                L"--api_server.authentication.enabled=false "
                L"--api_server.endpoints=http://127.0.0.1:"
                + std::to_wstring( LANTU_FR_API_PORT );

        STARTUPINFOW        si{};
        PROCESS_INFORMATION pi{};
        si.cb          = sizeof( si );
        si.dwFlags     = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;

        if( !::CreateProcessW( nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &pi ) )
        {
            aOutErr = "CreateProcessW failed (err=" + std::to_string( ::GetLastError() ) + ")";
            return false;
        }

        ::CloseHandle( pi.hThread );
        m_process = pi.hProcess;

        // 等待本地 API 服务就绪（最长 12 秒）
        for( int i = 0; i < 40; ++i )
        {
            DWORD exitCode = 0;
            if( ::GetExitCodeProcess( m_process, &exitCode ) && exitCode != STILL_ACTIVE )
            {
                aOutErr = "Freerouting API 进程提前退出 (code=" + std::to_string( exitCode ) + ")";
                terminateLocked();
                return false;
            }

            if( IsServerHealthy() )
                return true;

            std::this_thread::sleep_for( std::chrono::milliseconds( 300 ) );
        }

        aOutErr = "等待 Freerouting 本地 API 服务启动超时";
        return false;
    }

    ~LANTU_FR_DAEMON()
    {
        std::lock_guard<std::mutex> lock( m_mutex );
        terminateLocked();
    }

private:
    std::mutex m_mutex;
    HANDLE     m_process = nullptr;

    void terminateLocked()
    {
        if( m_process )
        {
            ::TerminateProcess( m_process, 0 );
            ::CloseHandle( m_process );
            m_process = nullptr;
        }
    }
};


static bool runFreeroutingCliFallback( const wxString& aExePath, const wxString& aDsnPath,
                                       const wxString& aSesPath, int aMaxPasses,
                                       const std::shared_ptr<std::atomic<bool>>& aCancelFlag,
                                       std::string& aOutErr )
{
    wxFileName   exeFn( aExePath );
    std::wstring workDir = exeFn.GetPath().ToStdWstring();
    std::wstring cmdLine =
            L"\"" + aExePath.ToStdWstring() + L"\" "
            L"-de \"" + aDsnPath.ToStdWstring() + L"\" "
            L"-do \"" + aSesPath.ToStdWstring() + L"\" "
            L"-mp " + std::to_wstring( std::max<int>( 1, aMaxPasses ) ) + L" "
            L"--gui.enabled=false";

    STARTUPINFOW        si{};
    PROCESS_INFORMATION pi{};
    si.cb          = sizeof( si );
    si.dwFlags     = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    if( !::CreateProcessW( nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &pi ) )
    {
        aOutErr = "启动 Freerouting CLI 失败";
        return false;
    }

    ::CloseHandle( pi.hThread );

    while( true )
    {
        DWORD waitRes = ::WaitForSingleObject( pi.hProcess, 250 );
        if( waitRes == WAIT_OBJECT_0 )
            break;

        if( aCancelFlag && aCancelFlag->load() )
        {
            ::TerminateProcess( pi.hProcess, 1 );
            ::CloseHandle( pi.hProcess );
            aOutErr = "用户已取消布线";
            return false;
        }
    }

    DWORD exitCode = 0;
    ::GetExitCodeProcess( pi.hProcess, &exitCode );
    ::CloseHandle( pi.hProcess );

    if( !wxFileExists( aSesPath ) )
    {
        aOutErr = "Freerouting CLI 未生成结果文件 (exitCode=" + std::to_string( exitCode ) + ")";
        return false;
    }

    return true;
}
#endif


// ============================================================================
// 1. 嘉立创风格自动布线规则配置弹窗
// ============================================================================

class LANTU_AUTOROUTE_CONFIG_DIALOG : public wxDialog
{
public:
    LANTU_AUTOROUTE_CONFIG_DIALOG( PCB_EDIT_FRAME* aFrame, const LANTU_AR_CONFIG& aDefaultCfg ) :
            wxDialog( aFrame, wxID_ANY, wxString::FromUTF8( "LantuEDA 一键自动布线设置" ),
                      wxDefaultPosition, wxDefaultSize,
                      wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER ),
            m_frame( aFrame ),
            m_config( aDefaultCfg )
    {
        auto* rootSizer = new wxBoxSizer( wxVERTICAL );

        // 顶部说明条
        auto* introText = new wxStaticText(
                this, wxID_ANY,
                wxString::FromUTF8( "设置默认布线规则与需跳过的网络（如 GND 铺铜网络），点击开始后将在 PCB 画布上实时渐进连线。" ) );
        introText->Wrap( FromDIP( 480 ) );
        rootSizer->Add( introText, 0, wxEXPAND | wxALL, FromDIP( 10 ) );

        // 1. 布线规则设置分组
        auto* ruleBox   = new wxStaticBoxSizer( wxVERTICAL, this, wxString::FromUTF8( "基础布线规则 (写入当前默认网络类)" ) );
        auto* ruleGrid  = new wxFlexGridSizer( 2, 4, FromDIP( 8 ), FromDIP( 10 ) );
        ruleGrid->AddGrowableCol( 1, 1 );
        ruleGrid->AddGrowableCol( 3, 1 );

        auto makeSpin = [&]( double aVal, double aMin, double aMax )
        {
            auto* sp = new wxSpinCtrlDouble( this, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                             wxDefaultSize, wxSP_ARROW_KEYS, aMin, aMax, aVal, 0.05 );
            sp->SetDigits( 3 );
            return sp;
        };

        m_trackWidthCtrl = makeSpin( m_config.trackWidthMm, 0.08, 10.0 );
        m_clearanceCtrl  = makeSpin( m_config.clearanceMm, 0.08, 10.0 );
        m_viaDiamCtrl    = makeSpin( m_config.viaDiamMm, 0.25, 5.0 );
        m_viaDrillCtrl   = makeSpin( m_config.viaDrillMm, 0.15, 3.0 );

        ruleGrid->Add( new wxStaticText( this, wxID_ANY, wxString::FromUTF8( "默认线宽 (mm):" ) ),
                       0, wxALIGN_CENTER_VERTICAL );
        ruleGrid->Add( m_trackWidthCtrl, 1, wxEXPAND );
        ruleGrid->Add( new wxStaticText( this, wxID_ANY, wxString::FromUTF8( "安全间距 (mm):" ) ),
                       0, wxALIGN_CENTER_VERTICAL );
        ruleGrid->Add( m_clearanceCtrl, 1, wxEXPAND );

        ruleGrid->Add( new wxStaticText( this, wxID_ANY, wxString::FromUTF8( "过孔外径 (mm):" ) ),
                       0, wxALIGN_CENTER_VERTICAL );
        ruleGrid->Add( m_viaDiamCtrl, 1, wxEXPAND );
        ruleGrid->Add( new wxStaticText( this, wxID_ANY, wxString::FromUTF8( "过孔孔径 (mm):" ) ),
                       0, wxALIGN_CENTER_VERTICAL );
        ruleGrid->Add( m_viaDrillCtrl, 1, wxEXPAND );

        ruleBox->Add( ruleGrid, 0, wxEXPAND | wxALL, FromDIP( 6 ) );
        rootSizer->Add( ruleBox, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 10 ) );

        // 2. 引擎与选项分组
        auto* optBox  = new wxStaticBoxSizer( wxVERTICAL, this, wxString::FromUTF8( "布线策略与选项" ) );
        auto* modeRow = new wxBoxSizer( wxHORIZONTAL );
        modeRow->Add( new wxStaticText( this, wxID_ANY, wxString::FromUTF8( "优化强度 (最大迭代轮次):" ) ),
                      0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP( 8 ) );

        wxArrayString modeChoices;
        modeChoices.Add( wxString::FromUTF8( "快速试布 (5 轮)" ) );
        modeChoices.Add( wxString::FromUTF8( "标准平衡 (15 轮，推荐)" ) );
        modeChoices.Add( wxString::FromUTF8( "精细优化 (30 轮)" ) );
        modeChoices.Add( wxString::FromUTF8( "深度优化 (60 轮)" ) );

        m_modeChoice = new wxChoice( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, modeChoices );
        m_modeChoice->SetSelection( 1 );
        modeRow->Add( m_modeChoice, 1, wxEXPAND );
        optBox->Add( modeRow, 0, wxEXPAND | wxALL, FromDIP( 6 ) );

        m_clearTracksChk = new wxCheckBox(
                this, wxID_ANY,
                wxString::FromUTF8( "布线前清空未锁定的已有走线和过孔（已锁定走线自动保护）" ) );
        m_clearTracksChk->SetValue( m_config.clearUnlockedBeforeRoute );

        m_livePreviewChk = new wxCheckBox(
                this, wxID_ANY,
                wxString::FromUTF8( "在 PCB 画布上实时渐进显示连线过程" ) );
        m_livePreviewChk->SetValue( m_config.liveProgressivePreview );

        optBox->Add( m_clearTracksChk, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 6 ) );
        optBox->Add( m_livePreviewChk, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 6 ) );
        rootSizer->Add( optBox, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 10 ) );

        // 3. 跳过网络列表（默认勾选 GND）
        auto* netBox = new wxStaticBoxSizer(
                wxVERTICAL, this,
                wxString::FromUTF8( "跳过自动布线的网络（勾选的网络不走线，建议跳过 GND 留给铺铜）" ) );

        m_netCheckList = new wxCheckListBox( this, wxID_ANY, wxDefaultPosition, FromDIP( wxSize( 460, 150 ) ) );

        if( BOARD* brd = m_frame->GetBoard() )
        {
            std::vector<wxString> netNames;
            for( NETINFO_ITEM* net : brd->GetNetInfo() )
            {
                if( net && net->GetNetCode() > 0 && !net->GetNetname().IsEmpty() )
                    netNames.push_back( net->GetNetname() );
            }

            std::sort( netNames.begin(), netNames.end(),
                       []( const wxString& a, const wxString& b )
                       {
                           bool ga = isLikelyGroundNet( a );
                           bool gb = isLikelyGroundNet( b );
                           if( ga != gb )
                               return ga;
                           return a.CmpNoCase( b ) < 0;
                       } );

            for( const wxString& name : netNames )
            {
                unsigned idx = m_netCheckList->Append( name );
                if( isLikelyGroundNet( name ) )
                    m_netCheckList->Check( idx, true );
            }
        }

        auto* netBtnRow = new wxBoxSizer( wxHORIZONTAL );
        auto* btnOnlyGnd = new wxButton( this, wxID_ANY, wxString::FromUTF8( "仅勾选地网络(GND)" ) );
        auto* btnUncheck = new wxButton( this, wxID_ANY, wxString::FromUTF8( "全部取消跳过" ) );
        netBtnRow->Add( btnOnlyGnd, 0, wxRIGHT, FromDIP( 6 ) );
        netBtnRow->Add( btnUncheck, 0 );

        btnOnlyGnd->Bind( wxEVT_BUTTON,
                          [this]( wxCommandEvent& )
                          {
                              for( unsigned i = 0; i < m_netCheckList->GetCount(); ++i )
                                  m_netCheckList->Check( i, isLikelyGroundNet( m_netCheckList->GetString( i ) ) );
                          } );
        btnUncheck->Bind( wxEVT_BUTTON,
                          [this]( wxCommandEvent& )
                          {
                              for( unsigned i = 0; i < m_netCheckList->GetCount(); ++i )
                                  m_netCheckList->Check( i, false );
                          } );

        netBox->Add( m_netCheckList, 1, wxEXPAND | wxALL, FromDIP( 6 ) );
        netBox->Add( netBtnRow, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 6 ) );
        rootSizer->Add( netBox, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 10 ) );

        // 4. 底部操作按钮
        auto* btnRow   = new wxBoxSizer( wxHORIZONTAL );
        auto* startBtn = new wxButton( this, wxID_OK, wxString::FromUTF8( "开始自动布线" ) );
        auto* cancelBtn = new wxButton( this, wxID_CANCEL, wxString::FromUTF8( "取消" ) );
        startBtn->SetDefault();

        btnRow->AddStretchSpacer( 1 );
        btnRow->Add( startBtn, 0, wxRIGHT, FromDIP( 8 ) );
        btnRow->Add( cancelBtn, 0 );
        rootSizer->Add( btnRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 10 ) );

        SetSizerAndFit( rootSizer );
        CentreOnParent();
    }

    LANTU_AR_CONFIG GetConfig() const
    {
        LANTU_AR_CONFIG cfg;
        cfg.trackWidthMm             = m_trackWidthCtrl->GetValue();
        cfg.clearanceMm              = m_clearanceCtrl->GetValue();
        cfg.viaDiamMm                = m_viaDiamCtrl->GetValue();
        cfg.viaDrillMm               = m_viaDrillCtrl->GetValue();
        cfg.clearUnlockedBeforeRoute = m_clearTracksChk->GetValue();
        cfg.liveProgressivePreview   = m_livePreviewChk->GetValue();

        static constexpr int kPassTable[] = { 5, 15, 30, 60 };
        int sel = std::clamp<int>( m_modeChoice->GetSelection(), 0, 3 );
        cfg.maxPasses = kPassTable[sel];

        for( unsigned i = 0; i < m_netCheckList->GetCount(); ++i )
        {
            if( m_netCheckList->IsChecked( i ) )
                cfg.ignoredNets.insert( m_netCheckList->GetString( i ) );
        }

        return cfg;
    }

private:
    PCB_EDIT_FRAME*   m_frame;
    LANTU_AR_CONFIG   m_config;
    wxSpinCtrlDouble* m_trackWidthCtrl = nullptr;
    wxSpinCtrlDouble* m_clearanceCtrl  = nullptr;
    wxSpinCtrlDouble* m_viaDiamCtrl    = nullptr;
    wxSpinCtrlDouble* m_viaDrillCtrl   = nullptr;
    wxChoice*         m_modeChoice     = nullptr;
    wxCheckBox*       m_clearTracksChk = nullptr;
    wxCheckBox*       m_livePreviewChk = nullptr;
    wxCheckListBox*   m_netCheckList   = nullptr;
};


// ============================================================================
// 2. 非模态画布悬浮进度条 + 后台渐进自动布线执行器
// ============================================================================

class LANTU_AUTOROUTE_OVERLAY_FRAME : public wxFrame
{
public:
    LANTU_AUTOROUTE_OVERLAY_FRAME( PCB_EDIT_FRAME* aPcbFrame, const wxString& aExePath,
                                   const LANTU_AR_CONFIG& aConfig ) :
            wxFrame( aPcbFrame, wxID_ANY, wxString::FromUTF8( "LantuEDA 自动布线进行中" ),
                     wxDefaultPosition, wxDefaultSize,
                     wxCAPTION | wxFRAME_FLOAT_ON_PARENT | wxFRAME_TOOL_WINDOW | wxCLIP_CHILDREN ),
            m_pcbFrame( aPcbFrame ),
            m_exePath( aExePath ),
            m_config( aConfig ),
            m_alive( std::make_shared<std::atomic<bool>>( true ) ),
            m_stopAndAccept( std::make_shared<std::atomic<bool>>( false ) ),
            m_cancelAndRevert( std::make_shared<std::atomic<bool>>( false ) ),
            m_finished( false ),
            m_pulseTimer( this )
    {
        auto* panel = new wxPanel( this );
        auto* sizer = new wxBoxSizer( wxVERTICAL );

        m_statusLabel = new wxStaticText( panel, wxID_ANY, wxString::FromUTF8( "正在准备网表并启动自动布线引擎..." ) );
        m_gauge       = new wxGauge( panel, wxID_ANY, 100, wxDefaultPosition, FromDIP( wxSize( 360, 14 ) ) );
        m_detailLabel = new wxStaticText( panel, wxID_ANY, wxString::FromUTF8( "提示：过程中可直接观察 PCB 画布实时连线" ) );
        m_detailLabel->SetForegroundColour( wxColour( 90, 100, 115 ) );

        auto* btnRow = new wxBoxSizer( wxHORIZONTAL );
        m_btnAccept  = new wxButton( panel, wxID_ANY, wxString::FromUTF8( "停止并采用当前走线" ) );
        m_btnCancel  = new wxButton( panel, wxID_ANY, wxString::FromUTF8( "取消并还原" ) );
        btnRow->AddStretchSpacer( 1 );
        btnRow->Add( m_btnAccept, 0, wxRIGHT, FromDIP( 8 ) );
        btnRow->Add( m_btnCancel, 0 );

        sizer->Add( m_statusLabel, 0, wxEXPAND | wxALL, FromDIP( 8 ) );
        sizer->Add( m_gauge, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 8 ) );
        sizer->Add( m_detailLabel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 8 ) );
        sizer->Add( btnRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP( 8 ) );

        panel->SetSizerAndFit( sizer );
        Fit();

        // 停靠在 PCB 窗口右上角，不遮挡板子中央走线过程
        wxPoint parentPos = aPcbFrame->GetScreenPosition();
        wxSize  parentSz  = aPcbFrame->GetSize();
        wxSize  mySz      = GetSize();
        SetPosition( wxPoint( parentPos.x + std::max<int>( 20, parentSz.x - mySz.x - FromDIP( 36 ) ),
                              parentPos.y + FromDIP( 96 ) ) );

        m_btnAccept->Bind( wxEVT_BUTTON,
                           [this]( wxCommandEvent& )
                           {
                               m_stopAndAccept->store( true );
                               m_btnAccept->Disable();
                               m_statusLabel->SetLabel( wxString::FromUTF8( "正在停止布线并采用当前已布走线..." ) );
                           } );

        m_btnCancel->Bind( wxEVT_BUTTON,
                           [this]( wxCommandEvent& )
                           {
                               m_cancelAndRevert->store( true );
                               m_btnAccept->Disable();
                               m_btnCancel->Disable();
                               m_statusLabel->SetLabel( wxString::FromUTF8( "正在取消布线并恢复原有走线..." ) );
                           } );

        Bind( wxEVT_TIMER,
              [this]( wxTimerEvent& )
              {
                  if( !m_finished )
                      m_gauge->Pulse();
              },
              m_pulseTimer.GetId() );

        Bind( wxEVT_CLOSE_WINDOW,
              [this]( wxCloseEvent& aEvt )
              {
                  if( !m_finished )
                  {
                      m_cancelAndRevert->store( true );
                      aEvt.Veto();
                      return;
                  }
                  aEvt.Skip();
              } );

        StartRouting();
    }

    ~LANTU_AUTOROUTE_OVERLAY_FRAME() override
    {
        m_alive->store( false );
        m_cancelAndRevert->store( true );
        if( m_pulseTimer.IsRunning() )
            m_pulseTimer.Stop();
        if( s_activeInstance == this )
            s_activeInstance = nullptr;
    }

    static LANTU_AUTOROUTE_OVERLAY_FRAME* s_activeInstance;

private:
    PCB_EDIT_FRAME*                           m_pcbFrame;
    wxString                                  m_exePath;
    LANTU_AR_CONFIG                           m_config;
    wxString                                  m_workDir;
    wxString                                  m_dsnPath;
    wxString                                  m_finalSesPath;
    std::vector<std::unique_ptr<PCB_TRACK>>   m_initialUnlockedBackup;
    std::shared_ptr<std::atomic<bool>>        m_alive;
    std::shared_ptr<std::atomic<bool>>        m_stopAndAccept;
    std::shared_ptr<std::atomic<bool>>        m_cancelAndRevert;
    bool                                      m_finished;
    wxTimer                                   m_pulseTimer;
    wxStaticText*                             m_statusLabel = nullptr;
    wxStaticText*                             m_detailLabel = nullptr;
    wxGauge*                                  m_gauge       = nullptr;
    wxButton*                                 m_btnAccept   = nullptr;
    wxButton*                                 m_btnCancel   = nullptr;

    void applySesFileToBoard( const wxString& aSesPath, const wxString& aCommitMsg )
    {
        if( !m_pcbFrame || !wxFileExists( aSesPath ) )
            return;

        if( TOOL_MANAGER* tools = m_pcbFrame->GetToolManager() )
            tools->RunAction( ACTIONS::selectionClear );

        BOARD_COMMIT commit( m_pcbFrame );
        try
        {
            DSN::ImportSpecctraSession( m_pcbFrame->GetBoard(), aSesPath, commit );
            commit.Push( aCommitMsg );
            m_pcbFrame->GetCanvas()->GetView()->MarkDirty();
            m_pcbFrame->GetCanvas()->Refresh();
            m_pcbFrame->OnModify();
        }
        catch( const IO_ERROR& )
        {
            commit.Revert();
        }
    }

    void restoreInitialTracks()
    {
        if( !m_pcbFrame )
            return;

        if( TOOL_MANAGER* tools = m_pcbFrame->GetToolManager() )
            tools->RunAction( ACTIONS::selectionClear );

        BOARD*       brd = m_pcbFrame->GetBoard();
        BOARD_COMMIT commit( m_pcbFrame );

        for( PCB_TRACK* tr : brd->Tracks() )
        {
            if( !tr->IsLocked() )
                commit.Remove( tr );
        }

        for( const std::unique_ptr<PCB_TRACK>& saved : m_initialUnlockedBackup )
        {
            if( saved )
                commit.Add( saved->Clone() );
        }

        commit.Push( wxString::FromUTF8( "LantuEDA 取消自动布线并恢复" ) );
        m_pcbFrame->GetCanvas()->GetView()->MarkDirty();
        m_pcbFrame->GetCanvas()->Refresh();
    }

    void StartRouting()
    {
        BOARD* brd = m_pcbFrame->GetBoard();

        // 1. 备份布线前的未锁定走线与过孔，支持随时取消还原
        for( PCB_TRACK* tr : brd->Tracks() )
        {
            if( !tr->IsLocked() )
                m_initialUnlockedBackup.emplace_back( static_cast<PCB_TRACK*>( tr->Clone() ) );
        }

        // 2. 将弹窗中的基础规则写入默认网络类
        if( auto& netSettings = brd->GetDesignSettings().m_NetSettings )
        {
            if( auto defClass = netSettings->GetDefaultNetclass() )
            {
                defClass->SetTrackWidth( KiROUND( m_config.trackWidthMm * pcbIUScale.IU_PER_MM ) );
                defClass->SetClearance( KiROUND( m_config.clearanceMm * pcbIUScale.IU_PER_MM ) );
                defClass->SetViaDiameter( KiROUND( m_config.viaDiamMm * pcbIUScale.IU_PER_MM ) );
                defClass->SetViaDrill( KiROUND( m_config.viaDrillMm * pcbIUScale.IU_PER_MM ) );
            }
        }
        brd->SynchronizeNetsAndNetClasses( false );

        // 3. 若勾选了清空未锁定旧线，则先清理画布再导出 DSN
        if( m_config.clearUnlockedBeforeRoute && !m_initialUnlockedBackup.empty() )
        {
            if( TOOL_MANAGER* tools = m_pcbFrame->GetToolManager() )
                tools->RunAction( ACTIONS::selectionClear );

            BOARD_COMMIT clearCommit( m_pcbFrame );
            for( PCB_TRACK* tr : brd->Tracks() )
            {
                if( !tr->IsLocked() )
                    clearCommit.Remove( tr );
            }
            clearCommit.Push( wxString::FromUTF8( "自动布线前清理未锁定走线" ) );
            m_pcbFrame->GetCanvas()->GetView()->MarkDirty();
            m_pcbFrame->GetCanvas()->Refresh();
        }

        // 4. 静默导出 Specctra DSN 至纯英文临时路径（过滤用户勾选跳过的网络）
        m_workDir      = createAsciiWorkDir();
        m_dsnPath      = m_workDir + wxS( "\\board.dsn" );
        m_finalSesPath = m_workDir + wxS( "\\board.ses" );

        try
        {
            DSN::ExportBoardToSpecctraFileForAutoroute( brd, m_dsnPath, m_config.ignoredNets );
        }
        catch( const IO_ERROR& ioe )
        {
            m_finished = true;
            wxMessageBox( wxString::FromUTF8( "导出自动布线数据 (.dsn) 失败:\n" ) + ioe.What(),
                          wxString::FromUTF8( "LantuEDA 自动布线" ), wxOK | wxICON_ERROR, m_pcbFrame );
            Destroy();
            return;
        }

        m_pulseTimer.Start( 120 );
        Show();

        // 5. 启动后台异步线程驱动内置 Freerouting 引擎
        auto aliveFlag   = m_alive;
        auto acceptFlag  = m_stopAndAccept;
        auto cancelFlag  = m_cancelAndRevert;
        wxString exePath = m_exePath;
        wxString dsnPath = m_dsnPath;
        wxString workDir = m_workDir;
        wxString finalSes = m_finalSesPath;
        int      maxPasses = m_config.maxPasses;
        bool     livePreview = m_config.liveProgressivePreview;

        std::thread( [this, aliveFlag, acceptFlag, cancelFlag, exePath, dsnPath, workDir, finalSes, maxPasses,
                      livePreview]()
                     {
                         runWorker( aliveFlag, acceptFlag, cancelFlag, exePath, dsnPath, workDir, finalSes,
                                    maxPasses, livePreview );
                     } )
                .detach();
    }

    void postStatus( const std::shared_ptr<std::atomic<bool>>& aAlive,
                     const wxString& aMain, const wxString& aDetail )
    {
        if( !aAlive->load() )
            return;

        CallAfter( [this, aAlive, aMain, aDetail]()
                   {
                       if( !aAlive->load() )
                           return;
                       if( m_statusLabel )
                           m_statusLabel->SetLabel( aMain );
                       if( m_detailLabel )
                           m_detailLabel->SetLabel( aDetail );
                   } );
    }

    void postLivePreview( const std::shared_ptr<std::atomic<bool>>& aAlive, const wxString& aSesPath )
    {
        if( !aAlive->load() )
            return;

        CallAfter( [this, aAlive, aSesPath]()
                   {
                       if( !aAlive->load() || m_finished )
                           return;
                       applySesFileToBoard( aSesPath, wxString::FromUTF8( "自动布线实时预览" ) );
                   } );
    }

    void postFinished( const std::shared_ptr<std::atomic<bool>>& aAlive, bool aSuccess,
                       bool aUserCancelled, const wxString& aSesPath, const wxString& aMessage )
    {
        if( !aAlive->load() )
            return;

        CallAfter( [this, aAlive, aSuccess, aUserCancelled, aSesPath, aMessage]()
                   {
                       if( !aAlive->load() )
                           return;

                       m_finished = true;
                       if( m_pulseTimer.IsRunning() )
                           m_pulseTimer.Stop();

                       if( aUserCancelled )
                       {
                           restoreInitialTracks();
                           m_pcbFrame->SetStatusText( wxString::FromUTF8( "已取消自动布线并恢复原状。" ) );
                       }
                       else if( aSuccess && wxFileExists( aSesPath ) )
                       {
                           applySesFileToBoard( aSesPath, wxString::FromUTF8( "LantuEDA 自动布线" ) );
                           m_pcbFrame->SetStatusText( aMessage );
                       }
                       else
                       {
                           restoreInitialTracks();
                           wxMessageBox( aMessage, wxString::FromUTF8( "LantuEDA 自动布线" ),
                                         wxOK | wxICON_WARNING, m_pcbFrame );
                       }

                       Destroy();
                   } );
    }

    void runWorker( std::shared_ptr<std::atomic<bool>> aAlive,
                    std::shared_ptr<std::atomic<bool>> aAcceptFlag,
                    std::shared_ptr<std::atomic<bool>> aCancelFlag,
                    wxString aExePath, wxString aDsnPath, wxString aWorkDir,
                    wxString aFinalSesPath, int aMaxPasses, bool aLivePreview )
    {
#ifdef __WXMSW__
        auto startTp = std::chrono::steady_clock::now();
        auto elapsedSecStr = [&]() -> wxString
        {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - startTp )
                              .count();
            return wxString::Format( wxS( "%.1fs" ), ms / 1000.0 );
        };

        std::string dsnRaw;
        if( !readBinaryFile( aDsnPath, dsnRaw ) )
        {
            postFinished( aAlive, false, false, wxEmptyString, wxString::FromUTF8( "读取临时 DSN 文件失败" ) );
            return;
        }

        // 优先走本地 REST API（支持实时拉取中间连线 + 随时停止并采用）
        postStatus( aAlive, wxString::FromUTF8( "正在连接内置 Freerouting 布线引擎..." ),
                    wxString::FromUTF8( "首次启动引擎约需 1~2 秒，后续秒级响应" ) );

        std::string daemonErr;
        bool        apiOk = LANTU_FR_DAEMON::Instance().EnsureRunning( aExePath, daemonErr );
        std::string jobId;

        if( apiOk )
        {
            try
            {
                // 1. 创建 Session
                HTTP_RESULT rSess = localApiRequest( L"POST", L"/v1/sessions/create", "{}" );
                if( rSess.statusCode < 200 || rSess.statusCode >= 300 )
                    throw std::runtime_error( "sessions/create HTTP " + std::to_string( rSess.statusCode ) );

                auto        jSess     = nlohmann::json::parse( rSess.body );
                std::string sessionId = jSess.value( "id", "" );
                if( sessionId.empty() )
                    throw std::runtime_error( "empty session id" );

                // 2. 创建并入队 Job
                nlohmann::json reqEnq = {
                    { "session_id", sessionId },
                    { "name", "board.dsn" },
                    { "priority", "NORMAL" }
                };
                HTTP_RESULT rJob = localApiRequest( L"POST", L"/v1/jobs/enqueue", reqEnq.dump() );
                if( rJob.statusCode < 200 || rJob.statusCode >= 300 )
                    throw std::runtime_error( "jobs/enqueue HTTP " + std::to_string( rJob.statusCode ) );

                auto jJob = nlohmann::json::parse( rJob.body );
                jobId     = jJob.value( "id", "" );
                if( jobId.empty() )
                    throw std::runtime_error( "empty job id" );

                std::wstring wJobId( jobId.begin(), jobId.end() );

                // 3. 写入布线轮次配置（部分版本为可选）
                nlohmann::json reqSettings = {
                    { "max_passes", aMaxPasses }
                };
                localApiRequest( L"POST", L"/v1/jobs/" + wJobId + L"/settings", reqSettings.dump(), 5000 );

                // 4. 上传 DSN 设计文件
                postStatus( aAlive, wxString::FromUTF8( "正在下发 PCB 网表与规则..." ),
                            wxString::FromUTF8( "最大优化轮次: " ) + wxString::Format( wxS( "%d" ), aMaxPasses ) );

                nlohmann::json reqIn = {
                    { "filename", "board.dsn" },
                    { "data", base64Encode( dsnRaw ) }
                };
                HTTP_RESULT rIn = localApiRequest( L"POST", L"/v1/jobs/" + wJobId + L"/input", reqIn.dump(), 30000 );
                if( rIn.statusCode < 200 || rIn.statusCode >= 300 )
                    throw std::runtime_error( "jobs/input HTTP " + std::to_string( rIn.statusCode ) );

                // 5. 启动布线
                HTTP_RESULT rStart = localApiRequest( L"PUT", L"/v1/jobs/" + wJobId + L"/start", "{}" );
                if( rStart.statusCode < 200 || rStart.statusCode >= 300 )
                    throw std::runtime_error( "jobs/start HTTP " + std::to_string( rStart.statusCode ) );

                // 6. 轮询状态并在画布上渐进刷新连线
                std::string lastSesB64;
                int         previewSeq      = 0;
                bool        cancelSent      = false;
                auto        lastPreviewPull = std::chrono::steady_clock::now();

                while( aAlive->load() )
                {
                    if( aCancelFlag->load() )
                    {
                        localApiRequest( L"PUT", L"/v1/jobs/" + wJobId + L"/cancel", "{}", 3000 );
                        postFinished( aAlive, false, true, wxEmptyString, wxEmptyString );
                        return;
                    }

                    if( aAcceptFlag->load() && !cancelSent )
                    {
                        localApiRequest( L"PUT", L"/v1/jobs/" + wJobId + L"/cancel", "{}", 3000 );
                        cancelSent = true;
                    }

                    HTTP_RESULT rStat = localApiRequest( L"GET", L"/v1/jobs/" + wJobId, "", 5000 );
                    std::string state = "RUNNING";
                    std::string stage = "ROUTING";

                    if( rStat.statusCode >= 200 && rStat.statusCode < 300 && !rStat.body.empty() )
                    {
                        auto jStat = nlohmann::json::parse( rStat.body, nullptr, false );
                        if( !jStat.is_discarded() )
                        {
                            state = jStat.value( "state", state );
                            stage = jStat.value( "stage", stage );
                        }
                    }

                    wxString stageCn = wxString::FromUTF8( "自动布线" );
                    if( stage == "FANOUT" )
                        stageCn = wxString::FromUTF8( "扇出过孔" );
                    else if( stage == "OPTIMIZATION" )
                        stageCn = wxString::FromUTF8( "走线优化" );

                    postStatus( aAlive,
                                wxString::FromUTF8( "正在自动布线 [" ) + stageCn + wxS( "] · 已耗时 " )
                                        + elapsedSecStr(),
                                wxString::FromUTF8( "画布实时同步中 · 随时可点击“停止并采用当前走线”" ) );

                    // 实时渐进拉取当前已布好的 .ses 并刷到 PCB 画布
                    auto nowTp = std::chrono::steady_clock::now();
                    bool shouldPullPreview = aLivePreview
                            && std::chrono::duration_cast<std::chrono::milliseconds>( nowTp - lastPreviewPull ).count() >= 1000;

                    bool isDone = ( state == "COMPLETED" || state == "CANCELLED"
                                    || state == "FAILED" || state == "TIMED_OUT" );

                    if( shouldPullPreview || isDone )
                    {
                        lastPreviewPull = nowTp;
                        HTTP_RESULT rOut = localApiRequest( L"GET", L"/v1/jobs/" + wJobId + L"/output", "", 15000 );
                        if( rOut.statusCode >= 200 && rOut.statusCode < 300 && !rOut.body.empty() )
                        {
                            auto jOut = nlohmann::json::parse( rOut.body, nullptr, false );
                            if( !jOut.is_discarded() && jOut.contains( "data" ) && jOut["data"].is_string() )
                            {
                                std::string b64 = jOut["data"].get<std::string>();
                                if( !b64.empty() && b64 != lastSesB64 )
                                {
                                    lastSesB64 = b64;
                                    std::string sesBytes = base64Decode( b64 );
                                    if( !sesBytes.empty() )
                                    {
                                        if( isDone )
                                        {
                                            writeBinaryFile( aFinalSesPath, sesBytes );
                                        }
                                        else
                                        {
                                            wxString prevPath = aWorkDir
                                                    + wxString::Format( wxS( "\\preview_%d.ses" ), ++previewSeq );
                                            if( writeBinaryFile( prevPath, sesBytes ) )
                                                postLivePreview( aAlive, prevPath );
                                        }
                                    }
                                }
                            }
                        }
                    }

                    if( isDone )
                    {
                        if( !wxFileExists( aFinalSesPath ) && !lastSesB64.empty() )
                            writeBinaryFile( aFinalSesPath, base64Decode( lastSesB64 ) );

                        if( wxFileExists( aFinalSesPath ) )
                        {
                            wxString doneMsg = ( state == "CANCELLED" )
                                    ? wxString::FromUTF8( "已停止并采用当前自动布线结果（耗时 " ) + elapsedSecStr() + wxString::FromUTF8( "）" )
                                    : wxString::FromUTF8( "自动布线完成！（总耗时 " ) + elapsedSecStr() + wxString::FromUTF8( "）" );
                            postFinished( aAlive, true, false, aFinalSesPath, doneMsg );
                            return;
                        }
                        else if( state == "FAILED" )
                        {
                            postFinished( aAlive, false, false, wxEmptyString,
                                          wxString::FromUTF8( "Freerouting 布线失败，请检查板框及设计规则。" ) );
                            return;
                        }
                    }

                    std::this_thread::sleep_for( std::chrono::milliseconds( 500 ) );
                }

                return;
            }
            catch( const std::exception& ex )
            {
                daemonErr = ex.what();
                apiOk     = false;
            }
        }

        // 若本地 API 建连/接口异常，自动无感降级为 CLI 静默模式兜底，确保永远可用
        if( !apiOk && aAlive->load() && !aCancelFlag->load() )
        {
            postStatus( aAlive,
                        wxString::FromUTF8( "正在使用高速命令行引擎自动布线..." ),
                        wxString::FromUTF8( "API 降级原因: " ) + wxString::FromUTF8( daemonErr ) );

            std::string cliErr;
            bool        cliOk = runFreeroutingCliFallback( aExePath, aDsnPath, aFinalSesPath,
                                                           aMaxPasses, aCancelFlag, cliErr );

            if( aCancelFlag->load() )
            {
                postFinished( aAlive, false, true, wxEmptyString, wxEmptyString );
            }
            else if( cliOk )
            {
                postFinished( aAlive, true, false, aFinalSesPath,
                              wxString::FromUTF8( "自动布线完成！（耗时 " ) + elapsedSecStr() + wxString::FromUTF8( "）" ) );
            }
            else
            {
                postFinished( aAlive, false, false, wxEmptyString,
                              wxString::FromUTF8( "自动布线未能完成: " ) + wxString::FromUTF8( cliErr ) );
            }
        }
#else
        postFinished( aAlive, false, false, wxEmptyString,
                      wxString::FromUTF8( "当前内置自动布线仅支持 Windows 平台。" ) );
#endif
    }
};

LANTU_AUTOROUTE_OVERLAY_FRAME* LANTU_AUTOROUTE_OVERLAY_FRAME::s_activeInstance = nullptr;

} // namespace


namespace LantuAutorouter
{

void ShowDialog( PCB_EDIT_FRAME* aFrame )
{
    if( !aFrame || !aFrame->GetBoard() )
        return;

    // 若已有布线任务在运行，直接聚焦悬浮状态条
    if( LANTU_AUTOROUTE_OVERLAY_FRAME::s_activeInstance )
    {
        LANTU_AUTOROUTE_OVERLAY_FRAME::s_activeInstance->Raise();
        return;
    }

    BOARD* brd = aFrame->GetBoard();

    // 1. 校验闭合板框（无板框时 Freerouting 会报错或走线飞出板外）
    BOX2I boardBBox = brd->GetBoardEdgesBoundingBox();
    if( boardBBox.GetWidth() <= 0 || boardBBox.GetHeight() <= 0 )
    {
        wxMessageBox( wxString::FromUTF8( "未检测到闭合板框！\n请先在 Edge.Cuts 层绘制闭合的电路板外框后再启动自动布线。" ),
                      wxString::FromUTF8( "LantuEDA 自动布线" ), wxOK | wxICON_WARNING, aFrame );
        return;
    }

    // 2. 自动定位内置或本机 freerouting.exe
    wxString exePath = findFreeroutingExecutable();
    if( exePath.IsEmpty() )
    {
        wxMessageBox( wxString::FromUTF8( "未找到内置 Freerouting 自动布线引擎！\n"
                                          "请确认程序目录下存在 freerouting\\freerouting.exe。" ),
                      wxString::FromUTF8( "LantuEDA 自动布线" ), wxOK | wxICON_ERROR, aFrame );
        return;
    }

    // 3. 从当前板子读取默认规则作为弹窗初始值
    LANTU_AR_CONFIG defCfg;
    if( auto& netSettings = brd->GetDesignSettings().m_NetSettings )
    {
        if( auto defClass = netSettings->GetDefaultNetclass() )
        {
            defCfg.trackWidthMm = static_cast<double>( defClass->GetTrackWidth() ) / pcbIUScale.IU_PER_MM;
            defCfg.clearanceMm  = static_cast<double>( defClass->GetClearance() ) / pcbIUScale.IU_PER_MM;
            defCfg.viaDiamMm    = static_cast<double>( defClass->GetViaDiameter() ) / pcbIUScale.IU_PER_MM;
            defCfg.viaDrillMm   = static_cast<double>( defClass->GetViaDrill() ) / pcbIUScale.IU_PER_MM;
        }
    }

    LANTU_AUTOROUTE_CONFIG_DIALOG dlg( aFrame, defCfg );
    if( dlg.ShowModal() != wxID_OK )
        return;

    LANTU_AR_CONFIG finalCfg = dlg.GetConfig();

    auto* runner = new LANTU_AUTOROUTE_OVERLAY_FRAME( aFrame, exePath, finalCfg );
    LANTU_AUTOROUTE_OVERLAY_FRAME::s_activeInstance = runner;
}

} // namespace LantuAutorouter