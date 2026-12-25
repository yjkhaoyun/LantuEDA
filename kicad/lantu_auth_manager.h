/*
 * LantuEDA Authentication & Session Manager (Windows DPAPI + WinHTTP)
 * Supports WeChat MP QR login, SMS login/binding, 14-day persistent login gate,
 * and shared authenticated HTTP client for cloud project sync.
 */

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <wx/string.h>

class wxWindow;

struct LANTU_USER_INFO
{
    int64_t  id       = 0;
    wxString username;
    wxString nickname;
    wxString phone;
    wxString avatar;
    bool     wxBound  = false;
};

struct LANTU_AUTH_SESSION
{
    wxString        token;
    int64_t         expireAtMs = 0; // Unix epoch in milliseconds
    LANTU_USER_INFO user;

    bool IsValidLocally() const;
};

struct LANTU_HTTP_RESULT
{
    int         statusCode = 0;
    std::string body;
    wxString    error;

    bool Ok() const { return statusCode >= 200 && statusCode < 300; }
};

struct LANTU_WX_QRCODE_RESULT
{
    bool        ok            = false;
    wxString    loginTicket;
    wxString    qrImageUrl;
    std::string qrImageBase64;
    int         expireSeconds = 300;
    wxString    error;
};

struct LANTU_WX_POLL_RESULT
{
    wxString           status;    // PENDING / NEED_BIND_PHONE / SUCCESS / EXPIRED / DISABLED / ERROR
    wxString           bindToken;
    LANTU_AUTH_SESSION session;
    wxString           error;
};

struct LANTU_SMS_RESULT
{
    bool     ok      = false;
    wxString message;
    bool     devMode = false;
    wxString error;
};

struct LANTU_LOGIN_RESULT
{
    bool               ok = false;
    LANTU_AUTH_SESSION session;
    wxString           error;
};

class LANTU_AUTH_MANAGER
{
public:
    static constexpr const char* DEFAULT_API_BASE_URL = "https://lantubom.com";

    static LANTU_AUTH_MANAGER& Instance();

    /// Returns API base URL (can be overridden by env var LANTU_API_BASE_URL)
    wxString GetApiBaseUrl() const;

    /// Returns %LOCALAPPDATA%\LantuEDA (auto-created)
    wxString GetDataDir() const;

    /// Returns %LOCALAPPDATA%\LantuEDA\workspace (auto-created)
    wxString GetWorkspaceRootDir() const;

    /// Startup mandatory login gate.
    /// Returns true if valid 14-day session exists or user completes login; false if cancelled.
    bool EnsureAuthenticated( wxWindow* aParent = nullptr );

    bool                      IsLoggedIn() const;
    const LANTU_AUTH_SESSION& GetSession() const { return m_session; }

    /// Encrypts and persists session to disk via Windows DPAPI
    void SaveSession( const LANTU_AUTH_SESSION& aSession );

    /// Clears in-memory session and removes local encrypted auth.dat
    void Logout();

    // --- Auth API calls (blocking; invoke from worker threads in UI) ---
    LANTU_WX_QRCODE_RESULT RequestWxQrCode();
    LANTU_WX_POLL_RESULT   PollWxLogin( const wxString& aTicket );
    LANTU_SMS_RESULT       SendSmsCode( const wxString& aPhone );
    LANTU_LOGIN_RESULT     BindPhoneForWeChat( const wxString& aBindToken,
                                               const wxString& aPhone,
                                               const wxString& aCode );
    LANTU_LOGIN_RESULT     LoginBySms( const wxString& aPhone, const wxString& aCode );

    /// Verifies current token via GET /api/eda/auth/me
    bool VerifySessionOnline( bool& aNetworkError );

    /// Generic WinHTTP request helper (also reused by Cloud Project Sync)
    LANTU_HTTP_RESULT HttpRequest(
            const std::string& aMethod,
            const std::string& aFullUrl,
            const std::string& aBody = "",
            const std::string& aContentType = "application/json; charset=utf-8",
            bool               aWithAuth = false,
            const std::vector<std::pair<std::string, std::string>>& aExtraHeaders = {} );

private:
    LANTU_AUTH_MANAGER() = default;
    ~LANTU_AUTH_MANAGER() = default;

    LANTU_AUTH_MANAGER( const LANTU_AUTH_MANAGER& ) = delete;
    LANTU_AUTH_MANAGER& operator=( const LANTU_AUTH_MANAGER& ) = delete;

    wxString getAuthFilePath() const;
    bool     loadSessionFromDisk();
    bool     saveSessionToDisk( const LANTU_AUTH_SESSION& aSession );

    LANTU_AUTH_SESSION m_session;
};
