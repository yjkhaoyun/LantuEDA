/*
 * LantuEDA Modal Login Dialog Implementation
 */

#include "lantu_login_dialog.h"
#include "../lantu_auth_manager.h"

#include <thread>

#include <wx/app.h>
#include <wx/base64.h>
#include <wx/bitmap.h>
#include <wx/button.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/panel.h>
#include <wx/simplebook.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/statline.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

namespace
{

const wxColour kBrandBlue( 22, 119, 255 );
const wxColour kBrandBlueLight( 230, 244, 255 );
const wxColour kBgWhite( 255, 255, 255 );
const wxColour kBorderGrey( 226, 232, 240 );
const wxColour kTextPrimary( 30, 41, 59 );
const wxColour kTextSecondary( 100, 116, 139 );
const wxColour kTextError( 220, 38, 38 );
const wxColour kTextSuccess( 22, 163, 74 );

void EnsureImageHandlers()
{
    if( !wxImage::FindHandler( wxBITMAP_TYPE_JPEG ) )
        wxImage::AddHandler( new wxJPEGHandler );
    if( !wxImage::FindHandler( wxBITMAP_TYPE_PNG ) )
        wxImage::AddHandler( new wxPNGHandler );
}

wxBitmap MakePlaceholderQrBitmap( int aSizePx, const wxString& aText )
{
    wxBitmap   bmp( aSizePx, aSizePx );
    wxMemoryDC dc( bmp );
    dc.SetBackground( wxBrush( wxColour( 248, 250, 252 ) ) );
    dc.Clear();
    dc.SetPen( wxPen( kBorderGrey, 1 ) );
    dc.SetBrush( *wxTRANSPARENT_BRUSH );
    dc.DrawRectangle( 0, 0, aSizePx, aSizePx );

    dc.SetTextForeground( kTextSecondary );
    wxFont font = dc.GetFont();
    font.SetPointSize( 10 );
    dc.SetFont( font );
    wxSize textSz = dc.GetTextExtent( aText );
    dc.DrawText( aText, ( aSizePx - textSz.x ) / 2, ( aSizePx - textSz.y ) / 2 );
    dc.SelectObject( wxNullBitmap );
    return bmp;
}

wxBitmap DecodeQrImageBytes( const void* aData, size_t aLen, int aTargetPx )
{
    if( !aData || aLen == 0 )
        return wxNullBitmap;

    EnsureImageHandlers();
    wxLogNull           suppressLogs;
    wxMemoryInputStream memStream( aData, aLen );
    wxImage             img;
    if( !img.LoadFile( memStream, wxBITMAP_TYPE_ANY ) || !img.IsOk() )
        return wxNullBitmap;

    img.Rescale( aTargetPx, aTargetPx, wxIMAGE_QUALITY_HIGH );
    return wxBitmap( img );
}

bool IsValidChinaPhone( const wxString& aPhone )
{
    if( aPhone.Length() != 11 || aPhone[0] != wxS( '1' ) )
        return false;
    if( aPhone[1] < wxS( '3' ) || aPhone[1] > wxS( '9' ) )
        return false;
    for( size_t i = 0; i < aPhone.Length(); ++i )
    {
        if( aPhone[i] < wxS( '0' ) || aPhone[i] > wxS( '9' ) )
            return false;
    }
    return true;
}

} // namespace


LANTU_LOGIN_DIALOG::LANTU_LOGIN_DIALOG( wxWindow* aParent ) :
        wxDialog( aParent, wxID_ANY,
                  wxString::FromUTF8( "登录 LantuEDA — 蓝兔智营" ),
                  wxDefaultPosition, wxDefaultSize,
                  wxDEFAULT_DIALOG_STYLE ),
        m_alive( std::make_shared<std::atomic<bool>>( true ) ),
        m_pollTimer( this ),
        m_smsCountdownTimer( this )
{
    SetBackgroundColour( kBgWhite );
    buildUi();

    Bind( wxEVT_TIMER, &LANTU_LOGIN_DIALOG::onPollTimer, this, m_pollTimer.GetId() );
    Bind( wxEVT_TIMER, &LANTU_LOGIN_DIALOG::onSmsCountdownTimer, this, m_smsCountdownTimer.GetId() );

    SetClientSize( FromDIP( wxSize( 400, 490 ) ) );
    CentreOnScreen();

    // Default to WeChat QR scan login
    switchPage( PAGE_WX_QR );
    startFetchQrCode();
}


LANTU_LOGIN_DIALOG::~LANTU_LOGIN_DIALOG()
{
    m_pollTimer.Stop();
    m_smsCountdownTimer.Stop();
    m_alive->store( false );
}


void LANTU_LOGIN_DIALOG::buildUi()
{
    wxBoxSizer* rootSizer = new wxBoxSizer( wxVERTICAL );

    // --- Header ---
    wxStaticText* title = new wxStaticText( this, wxID_ANY, wxString::FromUTF8( "LantuEDA" ) );
    wxFont        titleFont = title->GetFont();
    titleFont.SetPointSize( 19 );
    titleFont.SetWeight( wxFONTWEIGHT_BOLD );
    title->SetFont( titleFont );
    title->SetForegroundColour( kBrandBlue );

    wxStaticText* subtitle = new wxStaticText(
            this, wxID_ANY,
            wxString::FromUTF8( "登录蓝兔智营账号，开启 14 天免登与云端工程同步" ) );
    subtitle->SetForegroundColour( kTextSecondary );

    rootSizer->Add( title, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP( 22 ) );
    rootSizer->Add( subtitle, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP | wxBOTTOM, FromDIP( 8 ) );

    // --- Mode Switch Tabs ---
    m_tabBar = new wxPanel( this );
    m_tabBar->SetBackgroundColour( kBgWhite );
    wxBoxSizer* tabSizer = new wxBoxSizer( wxHORIZONTAL );

    m_btnTabWx  = new wxButton( m_tabBar, wxID_ANY, wxString::FromUTF8( "微信扫码登录" ),
                                wxDefaultPosition, FromDIP( wxSize( 150, 34 ) ) );
    m_btnTabSms = new wxButton( m_tabBar, wxID_ANY, wxString::FromUTF8( "手机号登录" ),
                                wxDefaultPosition, FromDIP( wxSize( 150, 34 ) ) );

    m_btnTabWx->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& )
    {
        switchPage( PAGE_WX_QR );
        if( m_currentTicket.IsEmpty() )
            startFetchQrCode();
    } );

    m_btnTabSms->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& )
    {
        switchPage( PAGE_SMS_LOGIN );
    } );

    tabSizer->AddStretchSpacer( 1 );
    tabSizer->Add( m_btnTabWx, 0, wxRIGHT, FromDIP( 10 ) );
    tabSizer->Add( m_btnTabSms, 0 );
    tabSizer->AddStretchSpacer( 1 );
    m_tabBar->SetSizer( tabSizer );

    rootSizer->Add( m_tabBar, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP( 8 ) );
    rootSizer->Add( new wxStaticLine( this ), 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP( 28 ) );

    // --- Stacked Pages ---
    m_book = new wxSimplebook( this );
    m_book->SetBackgroundColour( kBgWhite );

    // ==================== Page 0: WeChat QR ====================
    wxPanel*    qrPage  = new wxPanel( m_book );
    qrPage->SetBackgroundColour( kBgWhite );
    wxBoxSizer* qrSizer = new wxBoxSizer( wxVERTICAL );

    int qrPx = FromDIP( 210 );
    m_qrBitmap = new wxStaticBitmap(
            qrPage, wxID_ANY,
            MakePlaceholderQrBitmap( qrPx, wxString::FromUTF8( "正在加载二维码..." ) ),
            wxDefaultPosition, wxSize( qrPx, qrPx ) );

    m_qrStatus = new wxStaticText(
            qrPage, wxID_ANY,
            wxString::FromUTF8( "正在连接微信服务号生成登录二维码..." ),
            wxDefaultPosition, wxDefaultSize, wxALIGN_CENTER_HORIZONTAL );
    m_qrStatus->SetForegroundColour( kTextSecondary );

    m_btnRefreshQr = new wxButton( qrPage, wxID_ANY, wxString::FromUTF8( "刷新二维码" ),
                                   wxDefaultPosition, FromDIP( wxSize( 128, 32 ) ) );
    m_btnRefreshQr->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) { startFetchQrCode(); } );

    qrSizer->AddSpacer( FromDIP( 18 ) );
    qrSizer->Add( m_qrBitmap, 0, wxALIGN_CENTER_HORIZONTAL );
    qrSizer->Add( m_qrStatus, 0, wxEXPAND | wxTOP | wxLEFT | wxRIGHT, FromDIP( 14 ) );
    qrSizer->Add( m_btnRefreshQr, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP( 14 ) );
    qrSizer->AddStretchSpacer( 1 );
    qrPage->SetSizer( qrSizer );

    // ==================== Page 1: SMS Login ====================
    wxPanel*    smsPage  = new wxPanel( m_book );
    smsPage->SetBackgroundColour( kBgWhite );
    wxBoxSizer* smsSizer = new wxBoxSizer( wxVERTICAL );

    wxStaticText* smsPhoneLbl = new wxStaticText( smsPage, wxID_ANY, wxString::FromUTF8( "手机号码" ) );
    smsPhoneLbl->SetForegroundColour( kTextPrimary );
    m_smsPhoneInput = new wxTextCtrl( smsPage, wxID_ANY, wxEmptyString,
                                      wxDefaultPosition, FromDIP( wxSize( -1, 34 ) ) );
    m_smsPhoneInput->SetHint( wxString::FromUTF8( "请输入 11 位中国大陆手机号" ) );
    m_smsPhoneInput->SetMaxLength( 11 );

    wxStaticText* smsCodeLbl = new wxStaticText( smsPage, wxID_ANY, wxString::FromUTF8( "短信验证码" ) );
    smsCodeLbl->SetForegroundColour( kTextPrimary );

    wxBoxSizer* smsCodeRow = new wxBoxSizer( wxHORIZONTAL );
    m_smsCodeInput = new wxTextCtrl( smsPage, wxID_ANY, wxEmptyString,
                                     wxDefaultPosition, FromDIP( wxSize( -1, 34 ) ),
                                     wxTE_PROCESS_ENTER );
    m_smsCodeInput->SetHint( wxString::FromUTF8( "请输入 6 位验证码" ) );
    m_smsCodeInput->SetMaxLength( 6 );
    m_smsCodeInput->Bind( wxEVT_TEXT_ENTER, [this]( wxCommandEvent& ) { onSmsLoginClicked(); } );

    m_btnSendSms = new wxButton( smsPage, wxID_ANY, wxString::FromUTF8( "获取验证码" ),
                                 wxDefaultPosition, FromDIP( wxSize( 115, 34 ) ) );
    m_btnSendSms->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) { onSendSmsClicked( false ); } );

    smsCodeRow->Add( m_smsCodeInput, 1, wxRIGHT, FromDIP( 8 ) );
    smsCodeRow->Add( m_btnSendSms, 0 );

    m_btnDoSmsLogin = new wxButton( smsPage, wxID_ANY, wxString::FromUTF8( "登录 / 注册" ),
                                    wxDefaultPosition, FromDIP( wxSize( -1, 38 ) ) );
    m_btnDoSmsLogin->SetBackgroundColour( kBrandBlue );
    m_btnDoSmsLogin->SetForegroundColour( *wxWHITE );
    m_btnDoSmsLogin->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) { onSmsLoginClicked(); } );

    m_smsStatus = new wxStaticText( smsPage, wxID_ANY, wxEmptyString );
    m_smsStatus->Wrap( FromDIP( 330 ) );

    smsSizer->AddSpacer( FromDIP( 24 ) );
    smsSizer->Add( smsPhoneLbl, 0, wxBOTTOM, FromDIP( 6 ) );
    smsSizer->Add( m_smsPhoneInput, 0, wxEXPAND | wxBOTTOM, FromDIP( 14 ) );
    smsSizer->Add( smsCodeLbl, 0, wxBOTTOM, FromDIP( 6 ) );
    smsSizer->Add( smsCodeRow, 0, wxEXPAND | wxBOTTOM, FromDIP( 20 ) );
    smsSizer->Add( m_btnDoSmsLogin, 0, wxEXPAND | wxBOTTOM, FromDIP( 12 ) );
    smsSizer->Add( m_smsStatus, 0, wxEXPAND );
    smsSizer->AddStretchSpacer( 1 );

    wxBoxSizer* smsMargin = new wxBoxSizer( wxVERTICAL );
    smsMargin->Add( smsSizer, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP( 32 ) );
    smsPage->SetSizer( smsMargin );

    // ==================== Page 2: Bind Phone after WeChat Scan ====================
    wxPanel*    bindPage  = new wxPanel( m_book );
    bindPage->SetBackgroundColour( kBgWhite );
    wxBoxSizer* bindSizer = new wxBoxSizer( wxVERTICAL );

    wxStaticText* bindBanner = new wxStaticText(
            bindPage, wxID_ANY,
            wxString::FromUTF8( "微信验证成功！首次登录请绑定手机号，绑定后下次扫码即刻登录。" ) );
    bindBanner->SetForegroundColour( kTextSuccess );
    bindBanner->Wrap( FromDIP( 330 ) );

    wxStaticText* bindPhoneLbl = new wxStaticText( bindPage, wxID_ANY, wxString::FromUTF8( "绑定手机号" ) );
    bindPhoneLbl->SetForegroundColour( kTextPrimary );
    m_bindPhoneInput = new wxTextCtrl( bindPage, wxID_ANY, wxEmptyString,
                                       wxDefaultPosition, FromDIP( wxSize( -1, 34 ) ) );
    m_bindPhoneInput->SetHint( wxString::FromUTF8( "请输入 11 位中国大陆手机号" ) );
    m_bindPhoneInput->SetMaxLength( 11 );

    wxStaticText* bindCodeLbl = new wxStaticText( bindPage, wxID_ANY, wxString::FromUTF8( "短信验证码" ) );
    bindCodeLbl->SetForegroundColour( kTextPrimary );

    wxBoxSizer* bindCodeRow = new wxBoxSizer( wxHORIZONTAL );
    m_bindCodeInput = new wxTextCtrl( bindPage, wxID_ANY, wxEmptyString,
                                      wxDefaultPosition, FromDIP( wxSize( -1, 34 ) ),
                                      wxTE_PROCESS_ENTER );
    m_bindCodeInput->SetHint( wxString::FromUTF8( "请输入 6 位验证码" ) );
    m_bindCodeInput->SetMaxLength( 6 );
    m_bindCodeInput->Bind( wxEVT_TEXT_ENTER, [this]( wxCommandEvent& ) { onBindPhoneClicked(); } );

    m_btnSendBindSms = new wxButton( bindPage, wxID_ANY, wxString::FromUTF8( "获取验证码" ),
                                     wxDefaultPosition, FromDIP( wxSize( 115, 34 ) ) );
    m_btnSendBindSms->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) { onSendSmsClicked( true ); } );

    bindCodeRow->Add( m_bindCodeInput, 1, wxRIGHT, FromDIP( 8 ) );
    bindCodeRow->Add( m_btnSendBindSms, 0 );

    m_btnDoBind = new wxButton( bindPage, wxID_ANY, wxString::FromUTF8( "确认绑定并进入 LantuEDA" ),
                                wxDefaultPosition, FromDIP( wxSize( -1, 38 ) ) );
    m_btnDoBind->SetBackgroundColour( kBrandBlue );
    m_btnDoBind->SetForegroundColour( *wxWHITE );
    m_btnDoBind->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) { onBindPhoneClicked(); } );

    m_btnBackToQr = new wxButton( bindPage, wxID_ANY, wxString::FromUTF8( "返回重新扫码" ),
                                  wxDefaultPosition, FromDIP( wxSize( -1, 30 ) ) );
    m_btnBackToQr->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& )
    {
        m_currentBindToken.Clear();
        switchPage( PAGE_WX_QR );
        startFetchQrCode();
    } );

    m_bindStatus = new wxStaticText( bindPage, wxID_ANY, wxEmptyString );
    m_bindStatus->Wrap( FromDIP( 330 ) );

    bindSizer->AddSpacer( FromDIP( 16 ) );
    bindSizer->Add( bindBanner, 0, wxEXPAND | wxBOTTOM, FromDIP( 14 ) );
    bindSizer->Add( bindPhoneLbl, 0, wxBOTTOM, FromDIP( 6 ) );
    bindSizer->Add( m_bindPhoneInput, 0, wxEXPAND | wxBOTTOM, FromDIP( 12 ) );
    bindSizer->Add( bindCodeLbl, 0, wxBOTTOM, FromDIP( 6 ) );
    bindSizer->Add( bindCodeRow, 0, wxEXPAND | wxBOTTOM, FromDIP( 16 ) );
    bindSizer->Add( m_btnDoBind, 0, wxEXPAND | wxBOTTOM, FromDIP( 8 ) );
    bindSizer->Add( m_btnBackToQr, 0, wxEXPAND | wxBOTTOM, FromDIP( 8 ) );
    bindSizer->Add( m_bindStatus, 0, wxEXPAND );
    bindSizer->AddStretchSpacer( 1 );

    wxBoxSizer* bindMargin = new wxBoxSizer( wxVERTICAL );
    bindMargin->Add( bindSizer, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP( 32 ) );
    bindPage->SetSizer( bindMargin );

    m_book->AddPage( qrPage, wxS( "wx" ) );
    m_book->AddPage( smsPage, wxS( "sms" ) );
    m_book->AddPage( bindPage, wxS( "bind" ) );

    rootSizer->Add( m_book, 1, wxEXPAND );

    // --- Footer ---
    wxStaticText* footer = new wxStaticText(
            this, wxID_ANY,
            wxString::FromUTF8( "提示：未登录无法进入 LantuEDA，关闭窗口将退出软件" ) );
    footer->SetForegroundColour( kTextSecondary );
    wxFont footerFont = footer->GetFont();
    footerFont.SetPointSize( 8 );
    footer->SetFont( footerFont );

    rootSizer->Add( footer, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP | wxBOTTOM, FromDIP( 12 ) );

    SetSizer( rootSizer );
}


void LANTU_LOGIN_DIALOG::switchPage( PageIndex aPage )
{
    m_book->SetSelection( static_cast<size_t>( aPage ) );

    bool showTabs = ( aPage != PAGE_BIND_PHONE );
    m_tabBar->Show( showTabs );

    if( aPage == PAGE_WX_QR )
    {
        m_btnTabWx->SetBackgroundColour( kBrandBlueLight );
        m_btnTabWx->SetForegroundColour( kBrandBlue );
        m_btnTabSms->SetBackgroundColour( kBgWhite );
        m_btnTabSms->SetForegroundColour( kTextPrimary );
        if( !m_currentTicket.IsEmpty() && !m_pollTimer.IsRunning() )
            m_pollTimer.Start( 1500 );
    }
    else if( aPage == PAGE_SMS_LOGIN )
    {
        m_pollTimer.Stop();
        m_btnTabSms->SetBackgroundColour( kBrandBlueLight );
        m_btnTabSms->SetForegroundColour( kBrandBlue );
        m_btnTabWx->SetBackgroundColour( kBgWhite );
        m_btnTabWx->SetForegroundColour( kTextPrimary );
    }
    else
    {
        m_pollTimer.Stop();
    }

    Layout();
    Refresh();
}


void LANTU_LOGIN_DIALOG::startFetchQrCode()
{
    m_pollTimer.Stop();
    m_pollInFlight = false;
    m_currentTicket.Clear();
    uint64_t gen = ++m_qrGeneration;

    int qrPx = FromDIP( 210 );
    m_qrBitmap->SetBitmap( MakePlaceholderQrBitmap( qrPx, wxString::FromUTF8( "正在获取二维码..." ) ) );
    setStatusMessage( m_qrStatus, wxString::FromUTF8( "正在连接服务器生成微信登录二维码..." ), false );
    m_btnRefreshQr->Disable();

    auto alive = m_alive;
    std::thread( [this, alive, gen]()
    {
        LANTU_WX_QRCODE_RESULT res = LANTU_AUTH_MANAGER::Instance().RequestWxQrCode();

        // Fallback: if base64 was empty but URL exists, download image bytes in this worker thread
        std::string fallbackImgBytes;
        if( res.ok && res.qrImageBase64.empty() && !res.qrImageUrl.IsEmpty() )
        {
            LANTU_HTTP_RESULT imgRes = LANTU_AUTH_MANAGER::Instance().HttpRequest(
                    "GET", res.qrImageUrl.ToUTF8().data(), "", "", false );
            if( imgRes.Ok() )
                fallbackImgBytes = std::move( imgRes.body );
        }

        if( !wxTheApp )
            return;

        wxTheApp->CallAfter( [this, alive, gen, res = std::move( res ),
                              fallbackImgBytes = std::move( fallbackImgBytes )]()
        {
            if( !alive->load() || gen != m_qrGeneration )
                return;

            m_btnRefreshQr->Enable();

            if( !res.ok )
            {
                int px = FromDIP( 210 );
                m_qrBitmap->SetBitmap( MakePlaceholderQrBitmap( px, wxString::FromUTF8( "二维码加载失败" ) ) );
                setStatusMessage( m_qrStatus, res.error, true );
                return;
            }

            m_currentTicket = res.loginTicket;

            int      px = FromDIP( 210 );
            wxBitmap bmp;
            if( !res.qrImageBase64.empty() )
            {
                wxMemoryBuffer decoded = wxBase64Decode( res.qrImageBase64.c_str(),
                                                         res.qrImageBase64.size() );
                bmp = DecodeQrImageBytes( decoded.GetData(), decoded.GetDataLen(), px );
            }
            else if( !fallbackImgBytes.empty() )
            {
                bmp = DecodeQrImageBytes( fallbackImgBytes.data(), fallbackImgBytes.size(), px );
            }

            if( bmp.IsOk() )
            {
                m_qrBitmap->SetBitmap( bmp );
                setStatusMessage( m_qrStatus,
                                  wxString::FromUTF8( "请使用微信「扫一扫」关注并登录（5 分钟内有效）" ),
                                  false );
            }
            else
            {
                m_qrBitmap->SetBitmap( MakePlaceholderQrBitmap( px, wxString::FromUTF8( "图片解码失败" ) ) );
                setStatusMessage( m_qrStatus, wxString::FromUTF8( "二维码图片解码失败，请点击刷新重试" ), true );
            }

            m_qrBitmap->Refresh();
            if( m_book->GetSelection() == PAGE_WX_QR )
                m_pollTimer.Start( 1500 );
        } );
    } ).detach();
}


void LANTU_LOGIN_DIALOG::onPollTimer( wxTimerEvent& )
{
    if( m_pollInFlight || m_currentTicket.IsEmpty() || m_book->GetSelection() != PAGE_WX_QR )
        return;

    m_pollInFlight  = true;
    wxString ticket = m_currentTicket;
    uint64_t gen    = m_qrGeneration;
    auto     alive  = m_alive;

    std::thread( [this, alive, ticket, gen]()
    {
        LANTU_WX_POLL_RESULT res = LANTU_AUTH_MANAGER::Instance().PollWxLogin( ticket );

        if( !wxTheApp )
            return;

        wxTheApp->CallAfter( [this, alive, gen, res = std::move( res )]()
        {
            if( !alive->load() )
                return;

            m_pollInFlight = false;
            if( gen != m_qrGeneration )
                return;

            if( res.status == wxS( "PENDING" ) )
                return;

            if( res.status == wxS( "SUCCESS" ) )
            {
                m_pollTimer.Stop();
                LANTU_AUTH_MANAGER::Instance().SaveSession( res.session );
                EndModal( wxID_OK );
                return;
            }

            if( res.status == wxS( "NEED_BIND_PHONE" ) )
            {
                m_pollTimer.Stop();
                m_currentBindToken = res.bindToken;
                m_bindStatus->SetLabel( wxEmptyString );
                switchPage( PAGE_BIND_PHONE );
                m_bindPhoneInput->SetFocus();
                return;
            }

            if( res.status == wxS( "EXPIRED" ) )
            {
                m_pollTimer.Stop();
                m_currentTicket.Clear();
                int px = FromDIP( 210 );
                m_qrBitmap->SetBitmap( MakePlaceholderQrBitmap( px, wxString::FromUTF8( "二维码已过期" ) ) );
                setStatusMessage( m_qrStatus, wxString::FromUTF8( "登录二维码已过期，请点击下方按钮刷新" ), true );
                return;
            }

            if( res.status == wxS( "DISABLED" ) )
            {
                m_pollTimer.Stop();
                setStatusMessage( m_qrStatus,
                                  !res.error.IsEmpty() ? res.error : wxString::FromUTF8( "账号已被禁用" ),
                                  true );
                return;
            }
        } );
    } ).detach();
}


void LANTU_LOGIN_DIALOG::onSmsCountdownTimer( wxTimerEvent& )
{
    if( m_smsCountdownSec > 0 )
        --m_smsCountdownSec;

    if( m_smsCountdownSec <= 0 )
    {
        m_smsCountdownTimer.Stop();
        m_btnSendSms->SetLabel( wxString::FromUTF8( "获取验证码" ) );
        m_btnSendSms->Enable();
        m_btnSendBindSms->SetLabel( wxString::FromUTF8( "获取验证码" ) );
        m_btnSendBindSms->Enable();
    }
    else
    {
        wxString lbl = wxString::Format( wxString::FromUTF8( "%d 秒后重发" ), m_smsCountdownSec );
        m_btnSendSms->SetLabel( lbl );
        m_btnSendBindSms->SetLabel( lbl );
    }
}


bool LANTU_LOGIN_DIALOG::validatePhone( const wxString& aPhone, wxStaticText* aStatusLabel )
{
    if( !IsValidChinaPhone( aPhone ) )
    {
        setStatusMessage( aStatusLabel, wxString::FromUTF8( "请输入正确的 11 位中国大陆手机号" ), true );
        return false;
    }
    return true;
}


void LANTU_LOGIN_DIALOG::onSendSmsClicked( bool aIsBindMode )
{
    wxTextCtrl*   phoneCtrl = aIsBindMode ? m_bindPhoneInput : m_smsPhoneInput;
    wxStaticText* statusLbl = aIsBindMode ? m_bindStatus : m_smsStatus;

    wxString phone = phoneCtrl->GetValue().Strip( wxString::both );
    if( !validatePhone( phone, statusLbl ) )
        return;

    m_btnSendSms->Disable();
    m_btnSendBindSms->Disable();
    setStatusMessage( statusLbl, wxString::FromUTF8( "正在发送验证码..." ), false );

    auto alive = m_alive;
    std::thread( [this, alive, phone, aIsBindMode]()
    {
        LANTU_SMS_RESULT res = LANTU_AUTH_MANAGER::Instance().SendSmsCode( phone );
        if( !wxTheApp )
            return;

        wxTheApp->CallAfter( [this, alive, aIsBindMode, res = std::move( res )]()
        {
            if( !alive->load() )
                return;

            wxStaticText* lbl = aIsBindMode ? m_bindStatus : m_smsStatus;
            if( !res.ok )
            {
                m_btnSendSms->Enable();
                m_btnSendBindSms->Enable();
                setStatusMessage( lbl, res.error, true );
                return;
            }

            m_smsCountdownSec = 60;
            wxString cdLabel  = wxString::Format( wxString::FromUTF8( "%d 秒后重发" ), m_smsCountdownSec );
            m_btnSendSms->SetLabel( cdLabel );
            m_btnSendBindSms->SetLabel( cdLabel );
            m_smsCountdownTimer.Start( 1000 );

            setStatusMessage( lbl, res.message, false );
        } );
    } ).detach();
}


void LANTU_LOGIN_DIALOG::onSmsLoginClicked()
{
    wxString phone = m_smsPhoneInput->GetValue().Strip( wxString::both );
    wxString code  = m_smsCodeInput->GetValue().Strip( wxString::both );

    if( !validatePhone( phone, m_smsStatus ) )
        return;
    if( code.Length() < 4 )
    {
        setStatusMessage( m_smsStatus, wxString::FromUTF8( "请输入短信验证码" ), true );
        return;
    }

    m_btnDoSmsLogin->Disable();
    setStatusMessage( m_smsStatus, wxString::FromUTF8( "正在登录..." ), false );

    auto alive = m_alive;
    std::thread( [this, alive, phone, code]()
    {
        LANTU_LOGIN_RESULT res = LANTU_AUTH_MANAGER::Instance().LoginBySms( phone, code );
        if( !wxTheApp )
            return;

        wxTheApp->CallAfter( [this, alive, res = std::move( res )]()
        {
            if( !alive->load() )
                return;

            m_btnDoSmsLogin->Enable();
            if( !res.ok )
            {
                setStatusMessage( m_smsStatus, res.error, true );
                return;
            }

            LANTU_AUTH_MANAGER::Instance().SaveSession( res.session );
            EndModal( wxID_OK );
        } );
    } ).detach();
}


void LANTU_LOGIN_DIALOG::onBindPhoneClicked()
{
    wxString phone = m_bindPhoneInput->GetValue().Strip( wxString::both );
    wxString code  = m_bindCodeInput->GetValue().Strip( wxString::both );

    if( m_currentBindToken.IsEmpty() )
    {
        setStatusMessage( m_bindStatus, wxString::FromUTF8( "绑定凭证已失效，请返回重新扫码" ), true );
        return;
    }
    if( !validatePhone( phone, m_bindStatus ) )
        return;
    if( code.Length() < 4 )
    {
        setStatusMessage( m_bindStatus, wxString::FromUTF8( "请输入短信验证码" ), true );
        return;
    }

    m_btnDoBind->Disable();
    setStatusMessage( m_bindStatus, wxString::FromUTF8( "正在绑定手机号并登录..." ), false );

    wxString bindToken = m_currentBindToken;
    auto     alive     = m_alive;
    std::thread( [this, alive, bindToken, phone, code]()
    {
        LANTU_LOGIN_RESULT res = LANTU_AUTH_MANAGER::Instance().BindPhoneForWeChat( bindToken, phone, code );
        if( !wxTheApp )
            return;

        wxTheApp->CallAfter( [this, alive, res = std::move( res )]()
        {
            if( !alive->load() )
                return;

            m_btnDoBind->Enable();
            if( !res.ok )
            {
                setStatusMessage( m_bindStatus, res.error, true );
                return;
            }

            LANTU_AUTH_MANAGER::Instance().SaveSession( res.session );
            EndModal( wxID_OK );
        } );
    } ).detach();
}


void LANTU_LOGIN_DIALOG::setStatusMessage( wxStaticText* aLabel, const wxString& aMsg, bool aIsError )
{
    if( !aLabel )
        return;
    aLabel->SetForegroundColour( aIsError ? kTextError : kTextSecondary );
    aLabel->SetLabel( aMsg );
    aLabel->Wrap( FromDIP( 330 ) );
    if( aLabel->GetParent() )
        aLabel->GetParent()->Layout();
}
