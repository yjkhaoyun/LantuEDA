/*
 * LantuEDA Modal Login Dialog
 * Default: WeChat Service Account QR Code Scan Login
 * Secondary: Phone + SMS Verification Code Login
 * First-time WeChat scan seamlessly switches to Phone Binding view.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

#include <wx/dialog.h>
#include <wx/timer.h>

class wxButton;
class wxPanel;
class wxSimplebook;
class wxStaticBitmap;
class wxStaticText;
class wxTextCtrl;

class LANTU_LOGIN_DIALOG : public wxDialog
{
public:
    explicit LANTU_LOGIN_DIALOG( wxWindow* aParent );
    ~LANTU_LOGIN_DIALOG() override;

private:
    enum PageIndex
    {
        PAGE_WX_QR      = 0,
        PAGE_SMS_LOGIN  = 1,
        PAGE_BIND_PHONE = 2
    };

    void buildUi();
    void switchPage( PageIndex aPage );
    void startFetchQrCode();

    void onPollTimer( wxTimerEvent& aEvent );
    void onSmsCountdownTimer( wxTimerEvent& aEvent );
    void onSendSmsClicked( bool aIsBindMode );
    void onSmsLoginClicked();
    void onBindPhoneClicked();

    void setStatusMessage( wxStaticText* aLabel, const wxString& aMsg, bool aIsError );
    bool validatePhone( const wxString& aPhone, wxStaticText* aStatusLabel );

    // Lifetime guard for safe async worker callbacks
    std::shared_ptr<std::atomic<bool>> m_alive;

    // Top mode switcher
    wxPanel*  m_tabBar    = nullptr;
    wxButton* m_btnTabWx  = nullptr;
    wxButton* m_btnTabSms = nullptr;

    wxSimplebook* m_book  = nullptr;

    // Page 0: WeChat QR code login
    wxStaticBitmap* m_qrBitmap     = nullptr;
    wxStaticText*   m_qrStatus     = nullptr;
    wxButton*       m_btnRefreshQr = nullptr;

    // Page 1: Phone + SMS login
    wxTextCtrl*   m_smsPhoneInput = nullptr;
    wxTextCtrl*   m_smsCodeInput  = nullptr;
    wxButton*     m_btnSendSms    = nullptr;
    wxButton*     m_btnDoSmsLogin = nullptr;
    wxStaticText* m_smsStatus     = nullptr;

    // Page 2: First-time WeChat scan -> Bind Phone
    wxTextCtrl*   m_bindPhoneInput = nullptr;
    wxTextCtrl*   m_bindCodeInput  = nullptr;
    wxButton*     m_btnSendBindSms = nullptr;
    wxButton*     m_btnDoBind      = nullptr;
    wxButton*     m_btnBackToQr    = nullptr;
    wxStaticText* m_bindStatus     = nullptr;

    // State
    wxString m_currentTicket;
    wxString m_currentBindToken;
    uint64_t m_qrGeneration    = 0;
    bool     m_pollInFlight    = false;
    int      m_smsCountdownSec = 0;

    wxTimer m_pollTimer;
    wxTimer m_smsCountdownTimer;
};
