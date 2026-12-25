/*
 * LantuEDA Authentication & Session Manager Implementation
 */

#include "lantu_auth_manager.h"
#include "dialogs/lantu_login_dialog.h"

#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>

#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>

#ifdef _WIN32
#include <wx/msw/wrapwin.h>
#include <wincrypt.h>
#include <winhttp.h>
#pragma comment( lib, "winhttp.lib" )
#pragma comment( lib, "crypt32.lib" )
#endif

namespace
{

int64_t NowEpochMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>( system_clock::now().time_since_epoch() ).count();
}

// ============================================================================
// Lightweight self-contained JSON Parser & Builder (Zero external dependency)
// ============================================================================

struct MiniJson
{
    enum class Type { Null, Bool, Number, String, Object, Array };

    Type                                      type    = Type::Null;
    bool                                      boolVal = false;
    double                                    numVal  = 0.0;
    int64_t                                   intVal  = 0;
    std::string                               strVal;
    std::unordered_map<std::string, MiniJson> objVal;
    std::vector<MiniJson>                     arrVal;

    bool IsObject() const { return type == Type::Object; }
    bool Has( const std::string& aKey ) const { return IsObject() && objVal.count( aKey ) > 0; }

    std::string GetString( const std::string& aKey, const std::string& aDef = "" ) const
    {
        if( !Has( aKey ) )
            return aDef;
        const MiniJson& v = objVal.at( aKey );
        return v.type == Type::String ? v.strVal : aDef;
    }

    int64_t GetInt64( const std::string& aKey, int64_t aDef = 0 ) const
    {
        if( !Has( aKey ) )
            return aDef;
        const MiniJson& v = objVal.at( aKey );
        if( v.type == Type::Number )
            return v.intVal;
        return aDef;
    }

    bool GetBool( const std::string& aKey, bool aDef = false ) const
    {
        if( !Has( aKey ) )
            return aDef;
        const MiniJson& v = objVal.at( aKey );
        return v.type == Type::Bool ? v.boolVal : aDef;
    }

    const MiniJson* GetObject( const std::string& aKey ) const
    {
        if( !Has( aKey ) )
            return nullptr;
        const MiniJson& v = objVal.at( aKey );
        return v.type == Type::Object ? &v : nullptr;
    }
};

class MiniJsonParser
{
public:
    explicit MiniJsonParser( const std::string& aText ) : m_s( aText ), m_pos( 0 ) {}

    bool Parse( MiniJson& aOut )
    {
        skipWs();
        if( !parseValue( aOut ) )
            return false;
        skipWs();
        return true;
    }

private:
    const std::string& m_s;
    size_t             m_pos;

    void skipWs()
    {
        while( m_pos < m_s.size() && std::isspace( static_cast<unsigned char>( m_s[m_pos] ) ) )
            ++m_pos;
    }

    static void appendUtf8( std::string& aOut, uint32_t aCp )
    {
        if( aCp <= 0x7F )
        {
            aOut.push_back( static_cast<char>( aCp ) );
        }
        else if( aCp <= 0x7FF )
        {
            aOut.push_back( static_cast<char>( 0xC0 | ( aCp >> 6 ) ) );
            aOut.push_back( static_cast<char>( 0x80 | ( aCp & 0x3F ) ) );
        }
        else if( aCp <= 0xFFFF )
        {
            aOut.push_back( static_cast<char>( 0xE0 | ( aCp >> 12 ) ) );
            aOut.push_back( static_cast<char>( 0x80 | ( ( aCp >> 6 ) & 0x3F ) ) );
            aOut.push_back( static_cast<char>( 0x80 | ( aCp & 0x3F ) ) );
        }
        else if( aCp <= 0x10FFFF )
        {
            aOut.push_back( static_cast<char>( 0xF0 | ( aCp >> 18 ) ) );
            aOut.push_back( static_cast<char>( 0x80 | ( ( aCp >> 12 ) & 0x3F ) ) );
            aOut.push_back( static_cast<char>( 0x80 | ( ( aCp >> 6 ) & 0x3F ) ) );
            aOut.push_back( static_cast<char>( 0x80 | ( aCp & 0x3F ) ) );
        }
    }

    bool parseHex4( uint32_t& aOut )
    {
        if( m_pos + 4 > m_s.size() )
            return false;
        uint32_t val = 0;
        for( int i = 0; i < 4; ++i )
        {
            char c = m_s[m_pos++];
            val <<= 4;
            if( c >= '0' && c <= '9' )
                val |= static_cast<uint32_t>( c - '0' );
            else if( c >= 'a' && c <= 'f' )
                val |= static_cast<uint32_t>( c - 'a' + 10 );
            else if( c >= 'A' && c <= 'F' )
                val |= static_cast<uint32_t>( c - 'A' + 10 );
            else
                return false;
        }
        aOut = val;
        return true;
    }

    bool parseString( std::string& aOut )
    {
        if( m_pos >= m_s.size() || m_s[m_pos] != '"' )
            return false;
        ++m_pos;
        aOut.clear();
        while( m_pos < m_s.size() )
        {
            char c = m_s[m_pos++];
            if( c == '"' )
                return true;
            if( c == '\\' )
            {
                if( m_pos >= m_s.size() )
                    return false;
                char esc = m_s[m_pos++];
                switch( esc )
                {
                case '"':  aOut.push_back( '"' );  break;
                case '\\': aOut.push_back( '\\' ); break;
                case '/':  aOut.push_back( '/' );  break;
                case 'b':  aOut.push_back( '\b' ); break;
                case 'f':  aOut.push_back( '\f' ); break;
                case 'n':  aOut.push_back( '\n' ); break;
                case 'r':  aOut.push_back( '\r' ); break;
                case 't':  aOut.push_back( '\t' ); break;
                case 'u':
                {
                    uint32_t cp = 0;
                    if( !parseHex4( cp ) )
                        return false;
                    if( cp >= 0xD800 && cp <= 0xDBFF && m_pos + 2 <= m_s.size()
                        && m_s[m_pos] == '\\' && m_s[m_pos + 1] == 'u' )
                    {
                        m_pos += 2;
                        uint32_t low = 0;
                        if( !parseHex4( low ) )
                            return false;
                        cp = 0x10000 + ( ( ( cp - 0xD800 ) << 10 ) | ( low - 0xDC00 ) );
                    }
                    appendUtf8( aOut, cp );
                    break;
                }
                default:
                    aOut.push_back( esc );
                    break;
                }
            }
            else
            {
                aOut.push_back( c );
            }
        }
        return false;
    }

    bool parseValue( MiniJson& aOut )
    {
        skipWs();
        if( m_pos >= m_s.size() )
            return false;

        char c = m_s[m_pos];
        if( c == '{' )
            return parseObject( aOut );
        if( c == '[' )
            return parseArray( aOut );
        if( c == '"' )
        {
            aOut.type = MiniJson::Type::String;
            return parseString( aOut.strVal );
        }
        if( c == 't' && m_s.compare( m_pos, 4, "true" ) == 0 )
        {
            aOut.type    = MiniJson::Type::Bool;
            aOut.boolVal = true;
            m_pos += 4;
            return true;
        }
        if( c == 'f' && m_s.compare( m_pos, 5, "false" ) == 0 )
        {
            aOut.type    = MiniJson::Type::Bool;
            aOut.boolVal = false;
            m_pos += 5;
            return true;
        }
        if( c == 'n' && m_s.compare( m_pos, 4, "null" ) == 0 )
        {
            aOut.type = MiniJson::Type::Null;
            m_pos += 4;
            return true;
        }
        if( c == '-' || std::isdigit( static_cast<unsigned char>( c ) ) )
            return parseNumber( aOut );

        return false;
    }

    bool parseNumber( MiniJson& aOut )
    {
        size_t start = m_pos;
        if( m_s[m_pos] == '-' )
            ++m_pos;
        while( m_pos < m_s.size() && std::isdigit( static_cast<unsigned char>( m_s[m_pos] ) ) )
            ++m_pos;
        bool isFloat = false;
        if( m_pos < m_s.size() && m_s[m_pos] == '.' )
        {
            isFloat = true;
            ++m_pos;
            while( m_pos < m_s.size() && std::isdigit( static_cast<unsigned char>( m_s[m_pos] ) ) )
                ++m_pos;
        }
        if( m_pos < m_s.size() && ( m_s[m_pos] == 'e' || m_s[m_pos] == 'E' ) )
        {
            isFloat = true;
            ++m_pos;
            if( m_pos < m_s.size() && ( m_s[m_pos] == '+' || m_s[m_pos] == '-' ) )
                ++m_pos;
            while( m_pos < m_s.size() && std::isdigit( static_cast<unsigned char>( m_s[m_pos] ) ) )
                ++m_pos;
        }

        std::string numStr = m_s.substr( start, m_pos - start );
        aOut.type = MiniJson::Type::Number;
        try
        {
            aOut.numVal = std::stod( numStr );
            aOut.intVal = isFloat ? static_cast<int64_t>( aOut.numVal ) : std::stoll( numStr );
        }
        catch( ... )
        {
            return false;
        }
        return true;
    }

    bool parseObject( MiniJson& aOut )
    {
        aOut.type = MiniJson::Type::Object;
        aOut.objVal.clear();
        ++m_pos; // '{'
        skipWs();
        if( m_pos < m_s.size() && m_s[m_pos] == '}' )
        {
            ++m_pos;
            return true;
        }
        while( m_pos < m_s.size() )
        {
            skipWs();
            std::string key;
            if( !parseString( key ) )
                return false;
            skipWs();
            if( m_pos >= m_s.size() || m_s[m_pos] != ':' )
                return false;
            ++m_pos;
            MiniJson val;
            if( !parseValue( val ) )
                return false;
            aOut.objVal[key] = std::move( val );
            skipWs();
            if( m_pos < m_s.size() && m_s[m_pos] == ',' )
            {
                ++m_pos;
                continue;
            }
            if( m_pos < m_s.size() && m_s[m_pos] == '}' )
            {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parseArray( MiniJson& aOut )
    {
        aOut.type = MiniJson::Type::Array;
        aOut.arrVal.clear();
        ++m_pos; // '['
        skipWs();
        if( m_pos < m_s.size() && m_s[m_pos] == ']' )
        {
            ++m_pos;
            return true;
        }
        while( m_pos < m_s.size() )
        {
            MiniJson elem;
            if( !parseValue( elem ) )
                return false;
            aOut.arrVal.push_back( std::move( elem ) );
            skipWs();
            if( m_pos < m_s.size() && m_s[m_pos] == ',' )
            {
                ++m_pos;
                continue;
            }
            if( m_pos < m_s.size() && m_s[m_pos] == ']' )
            {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }
};

std::string EscapeJson( const std::string& aStr )
{
    std::string out;
    out.reserve( aStr.size() + 8 );
    for( unsigned char c : aStr )
    {
        switch( c )
        {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b";  break;
        case '\f': out += "\\f";  break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if( c < 0x20 )
            {
                char buf[8];
                std::snprintf( buf, sizeof( buf ), "\\u%04x", c );
                out += buf;
            }
            else
            {
                out.push_back( static_cast<char>( c ) );
            }
            break;
        }
    }
    return out;
}

std::string UrlEncode( const std::string& aStr )
{
    static const char* kHex = "0123456789ABCDEF";
    std::string        out;
    out.reserve( aStr.size() * 2 );
    for( unsigned char c : aStr )
    {
        if( std::isalnum( c ) || c == '-' || c == '_' || c == '.' || c == '~' )
        {
            out.push_back( static_cast<char>( c ) );
        }
        else
        {
            out.push_back( '%' );
            out.push_back( kHex[( c >> 4 ) & 0x0F] );
            out.push_back( kHex[c & 0x0F] );
        }
    }
    return out;
}

wxString ExtractJsonError( const std::string& aBody, const wxString& aFallback )
{
    MiniJson root;
    if( MiniJsonParser( aBody ).Parse( root ) && root.IsObject() )
    {
        std::string err = root.GetString( "error" );
        if( err.empty() )
            err = root.GetString( "message" );
        if( !err.empty() )
            return wxString::FromUTF8( err.c_str() );
    }
    return aFallback;
}

void ParseUserDto( const MiniJson* aUserObj, LANTU_USER_INFO& aUser )
{
    if( !aUserObj || !aUserObj->IsObject() )
        return;

    aUser.id       = aUserObj->GetInt64( "id", 0 );
    aUser.username = wxString::FromUTF8( aUserObj->GetString( "username" ).c_str() );
    aUser.nickname = wxString::FromUTF8( aUserObj->GetString( "nickname" ).c_str() );
    aUser.phone    = wxString::FromUTF8( aUserObj->GetString( "phone" ).c_str() );
    aUser.avatar   = wxString::FromUTF8( aUserObj->GetString( "avatar" ).c_str() );
    aUser.wxBound  = aUserObj->GetBool( "wxBound", false );
}

bool ParseSessionPayload( const MiniJson& aRoot, LANTU_AUTH_SESSION& aSession )
{
    std::string token = aRoot.GetString( "token" );
    if( token.empty() )
        return false;

    aSession.token = wxString::FromUTF8( token.c_str() );
    int64_t expireAt = aRoot.GetInt64( "expireAt", 0 );
    if( expireAt <= 0 )
    {
        int64_t expiresIn = aRoot.GetInt64( "expiresInMs", 1209600000LL );
        expireAt = NowEpochMs() + expiresIn;
    }
    aSession.expireAtMs = expireAt;
    ParseUserDto( aRoot.GetObject( "user" ), aSession.user );
    return true;
}

#ifdef _WIN32
std::wstring Utf8ToWide( const std::string& aUtf8 )
{
    if( aUtf8.empty() )
        return L"";
    int len = MultiByteToWideChar( CP_UTF8, 0, aUtf8.data(), static_cast<int>( aUtf8.size() ), nullptr, 0 );
    if( len <= 0 )
        return L"";
    std::wstring wide( static_cast<size_t>( len ), L'\0' );
    MultiByteToWideChar( CP_UTF8, 0, aUtf8.data(), static_cast<int>( aUtf8.size() ), wide.data(), len );
    return wide;
}

struct WinHttpHandleGuard
{
    HINTERNET handle = nullptr;
    explicit WinHttpHandleGuard( HINTERNET aHandle = nullptr ) : handle( aHandle ) {}
    ~WinHttpHandleGuard()
    {
        if( handle )
            WinHttpCloseHandle( handle );
    }
};
#endif

} // namespace


// ============================================================================
// LANTU_AUTH_SESSION
// ============================================================================

bool LANTU_AUTH_SESSION::IsValidLocally() const
{
    if( token.IsEmpty() )
        return false;
    // Leave 60s safety margin before expiration
    return expireAtMs > ( NowEpochMs() + 60000LL );
}


// ============================================================================
// LANTU_AUTH_MANAGER
// ============================================================================

LANTU_AUTH_MANAGER& LANTU_AUTH_MANAGER::Instance()
{
    static LANTU_AUTH_MANAGER s_instance;
    return s_instance;
}


wxString LANTU_AUTH_MANAGER::GetApiBaseUrl() const
{
    wxString envUrl;
    if( wxGetEnv( wxS( "LANTU_API_BASE_URL" ), &envUrl ) && !envUrl.IsEmpty() )
    {
        while( envUrl.EndsWith( wxS( "/" ) ) )
            envUrl.RemoveLast();
        return envUrl;
    }
    return wxString::FromUTF8( DEFAULT_API_BASE_URL );
}


wxString LANTU_AUTH_MANAGER::GetDataDir() const
{
    wxString baseDir;
#ifdef _WIN32
    if( !wxGetEnv( wxS( "LOCALAPPDATA" ), &baseDir ) || baseDir.IsEmpty() )
        baseDir = wxStandardPaths::Get().GetUserLocalDataDir();
    wxFileName fn( baseDir, wxEmptyString );
    fn.AppendDir( wxS( "LantuEDA" ) );
    wxString dir = fn.GetPath();
#else
    wxFileName fn( wxStandardPaths::Get().GetUserLocalDataDir(), wxEmptyString );
    wxString   dir = fn.GetPath();
#endif
    if( !wxDirExists( dir ) )
        wxFileName::Mkdir( dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
    return dir;
}


wxString LANTU_AUTH_MANAGER::GetWorkspaceRootDir() const
{
    wxFileName fn( GetDataDir(), wxEmptyString );
    fn.AppendDir( wxS( "workspace" ) );
    wxString dir = fn.GetPath();
    if( !wxDirExists( dir ) )
        wxFileName::Mkdir( dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
    return dir;
}


wxString LANTU_AUTH_MANAGER::getAuthFilePath() const
{
    wxFileName fn( GetDataDir(), wxS( "auth.dat" ) );
    return fn.GetFullPath();
}


bool LANTU_AUTH_MANAGER::IsLoggedIn() const
{
    return m_session.IsValidLocally();
}


void LANTU_AUTH_MANAGER::SaveSession( const LANTU_AUTH_SESSION& aSession )
{
    m_session = aSession;
    saveSessionToDisk( aSession );
}


void LANTU_AUTH_MANAGER::Logout()
{
    m_session = LANTU_AUTH_SESSION();
    wxString path = getAuthFilePath();
    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


bool LANTU_AUTH_MANAGER::saveSessionToDisk( const LANTU_AUTH_SESSION& aSession )
{
    std::string json = "{";
    json += "\"token\":\"" + EscapeJson( aSession.token.ToUTF8().data() ) + "\",";
    json += "\"expireAt\":" + std::to_string( aSession.expireAtMs ) + ",";
    json += "\"user\":{";
    json += "\"id\":" + std::to_string( aSession.user.id ) + ",";
    json += "\"username\":\"" + EscapeJson( aSession.user.username.ToUTF8().data() ) + "\",";
    json += "\"nickname\":\"" + EscapeJson( aSession.user.nickname.ToUTF8().data() ) + "\",";
    json += "\"phone\":\"" + EscapeJson( aSession.user.phone.ToUTF8().data() ) + "\",";
    json += "\"avatar\":\"" + EscapeJson( aSession.user.avatar.ToUTF8().data() ) + "\",";
    json += "\"wxBound\":" + std::string( aSession.user.wxBound ? "true" : "false" );
    json += "}}";

    std::string outBytes = json;

#ifdef _WIN32
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>( const_cast<char*>( json.data() ) );
    inBlob.cbData = static_cast<DWORD>( json.size() );

    DATA_BLOB outBlob{};
    if( !CryptProtectData( &inBlob, L"LantuEDA Auth", nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &outBlob ) )
    {
        return false;
    }

    outBytes.assign( reinterpret_cast<const char*>( outBlob.pbData ), outBlob.cbData );
    LocalFree( outBlob.pbData );
#endif

    std::filesystem::path fsPath( getAuthFilePath().ToStdWstring() );
    std::ofstream         ofs( fsPath, std::ios::binary | std::ios::trunc );
    if( !ofs.is_open() )
        return false;
    ofs.write( outBytes.data(), static_cast<std::streamsize>( outBytes.size() ) );
    return ofs.good();
}


bool LANTU_AUTH_MANAGER::loadSessionFromDisk()
{
    wxString path = getAuthFilePath();
    if( !wxFileExists( path ) )
        return false;

    std::filesystem::path fsPath( path.ToStdWstring() );
    std::ifstream         ifs( fsPath, std::ios::binary );
    if( !ifs.is_open() )
        return false;

    std::string raw( ( std::istreambuf_iterator<char>( ifs ) ), std::istreambuf_iterator<char>() );
    if( raw.empty() )
        return false;

    std::string json = raw;

#ifdef _WIN32
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>( raw.data() );
    inBlob.cbData = static_cast<DWORD>( raw.size() );

    DATA_BLOB outBlob{};
    if( !CryptUnprotectData( &inBlob, nullptr, nullptr, nullptr, nullptr,
                             CRYPTPROTECT_UI_FORBIDDEN, &outBlob ) )
    {
        return false;
    }

    json.assign( reinterpret_cast<const char*>( outBlob.pbData ), outBlob.cbData );
    LocalFree( outBlob.pbData );
#endif

    MiniJson root;
    if( !MiniJsonParser( json ).Parse( root ) || !root.IsObject() )
        return false;

    LANTU_AUTH_SESSION loaded;
    if( !ParseSessionPayload( root, loaded ) )
        return false;

    m_session = loaded;
    return true;
}


bool LANTU_AUTH_MANAGER::VerifySessionOnline( bool& aNetworkError )
{
    aNetworkError = false;
    if( !m_session.IsValidLocally() )
        return false;

    std::string       url = std::string( GetApiBaseUrl().ToUTF8().data() ) + "/api/eda/auth/me";
    LANTU_HTTP_RESULT res = HttpRequest( "GET", url, "", "application/json", true );

    if( res.statusCode == 0 )
    {
        aNetworkError = true;
        return false;
    }

    if( !res.Ok() )
        return false;

    MiniJson root;
    if( !MiniJsonParser( res.body ).Parse( root ) || !root.IsObject() )
        return false;

    if( !root.GetBool( "valid", false ) )
        return false;

    // Refresh cached user profile fields from server
    if( const MiniJson* userObj = root.GetObject( "user" ) )
    {
        ParseUserDto( userObj, m_session.user );
        saveSessionToDisk( m_session );
    }
    return true;
}


bool LANTU_AUTH_MANAGER::EnsureAuthenticated( wxWindow* aParent )
{
    if( loadSessionFromDisk() && m_session.IsValidLocally() )
    {
        bool networkError = false;
        if( VerifySessionOnline( networkError ) )
            return true;

        // If user is temporarily offline but holds an unexpired local 14-day DPAPI credential, allow entry
        if( networkError && m_session.IsValidLocally() )
            return true;

        // Server explicitly rejected token (401/403): clear stale session and force re-login
        Logout();
    }

    LANTU_LOGIN_DIALOG dlg( aParent );
    if( dlg.ShowModal() == wxID_OK && IsLoggedIn() )
        return true;

    return false;
}


LANTU_WX_QRCODE_RESULT LANTU_AUTH_MANAGER::RequestWxQrCode()
{
    LANTU_WX_QRCODE_RESULT out;
    std::string            url = std::string( GetApiBaseUrl().ToUTF8().data() ) + "/api/eda/auth/wx/qrcode";
    LANTU_HTTP_RESULT      res = HttpRequest( "POST", url, "{}", "application/json; charset=utf-8", false );

    if( !res.Ok() )
    {
        out.error = !res.error.IsEmpty()
                        ? res.error
                        : ExtractJsonError( res.body, wxString::FromUTF8( "获取微信二维码失败，请检查网络连接" ) );
        return out;
    }

    MiniJson root;
    if( !MiniJsonParser( res.body ).Parse( root ) || !root.IsObject() )
    {
        out.error = wxString::FromUTF8( "解析登录二维码响应失败" );
        return out;
    }

    out.loginTicket   = wxString::FromUTF8( root.GetString( "loginTicket" ).c_str() );
    out.qrImageUrl    = wxString::FromUTF8( root.GetString( "qrImageUrl" ).c_str() );
    out.qrImageBase64 = root.GetString( "qrImageBase64" );
    out.expireSeconds = static_cast<int>( root.GetInt64( "expireSeconds", 300 ) );

    if( out.loginTicket.IsEmpty() )
    {
        out.error = ExtractJsonError( res.body, wxString::FromUTF8( "未返回有效的扫码登录凭证" ) );
        return out;
    }

    out.ok = true;
    return out;
}


LANTU_WX_POLL_RESULT LANTU_AUTH_MANAGER::PollWxLogin( const wxString& aTicket )
{
    LANTU_WX_POLL_RESULT out;
    std::string          url = std::string( GetApiBaseUrl().ToUTF8().data() )
                               + "/api/eda/auth/wx/poll?ticket="
                               + UrlEncode( aTicket.ToUTF8().data() );

    LANTU_HTTP_RESULT res = HttpRequest( "GET", url, "", "application/json", false );
    if( !res.Ok() )
    {
        out.status = wxS( "ERROR" );
        out.error  = !res.error.IsEmpty()
                         ? res.error
                         : ExtractJsonError( res.body, wxString::FromUTF8( "轮询登录状态失败" ) );
        return out;
    }

    MiniJson root;
    if( !MiniJsonParser( res.body ).Parse( root ) || !root.IsObject() )
    {
        out.status = wxS( "ERROR" );
        out.error  = wxString::FromUTF8( "解析登录状态失败" );
        return out;
    }

    out.status    = wxString::FromUTF8( root.GetString( "status", "EXPIRED" ).c_str() );
    out.bindToken = wxString::FromUTF8( root.GetString( "bindToken" ).c_str() );
    out.error     = wxString::FromUTF8( root.GetString( "error" ).c_str() );

    if( out.status == wxS( "SUCCESS" ) )
    {
        if( !ParseSessionPayload( root, out.session ) )
        {
            out.status = wxS( "ERROR" );
            out.error  = wxString::FromUTF8( "登录凭证解析失败，请重试" );
        }
    }
    return out;
}


LANTU_SMS_RESULT LANTU_AUTH_MANAGER::SendSmsCode( const wxString& aPhone )
{
    LANTU_SMS_RESULT out;
    std::string      url  = std::string( GetApiBaseUrl().ToUTF8().data() ) + "/api/eda/auth/sms/send";
    std::string      body = "{\"phone\":\"" + EscapeJson( aPhone.ToUTF8().data() ) + "\"}";

    LANTU_HTTP_RESULT res = HttpRequest( "POST", url, body, "application/json; charset=utf-8", false );
    if( !res.Ok() )
    {
        out.error = !res.error.IsEmpty()
                        ? res.error
                        : ExtractJsonError( res.body, wxString::FromUTF8( "发送验证码失败，请稍后重试" ) );
        return out;
    }

    MiniJson root;
    if( MiniJsonParser( res.body ).Parse( root ) && root.IsObject() )
    {
        out.message = wxString::FromUTF8( root.GetString( "msg", "验证码已发送" ).c_str() );
        out.devMode = root.GetBool( "devMode", false );
    }
    else
    {
        out.message = wxString::FromUTF8( "验证码已发送，请注意查收" );
    }
    out.ok = true;
    return out;
}


LANTU_LOGIN_RESULT LANTU_AUTH_MANAGER::BindPhoneForWeChat( const wxString& aBindToken,
                                                           const wxString& aPhone,
                                                           const wxString& aCode )
{
    LANTU_LOGIN_RESULT out;
    std::string        url  = std::string( GetApiBaseUrl().ToUTF8().data() ) + "/api/eda/auth/bind-phone";
    std::string        body = "{\"bindToken\":\"" + EscapeJson( aBindToken.ToUTF8().data() )
                              + "\",\"phone\":\"" + EscapeJson( aPhone.ToUTF8().data() )
                              + "\",\"code\":\"" + EscapeJson( aCode.ToUTF8().data() ) + "\"}";

    LANTU_HTTP_RESULT res = HttpRequest( "POST", url, body, "application/json; charset=utf-8", false );
    if( !res.Ok() )
    {
        out.error = !res.error.IsEmpty()
                        ? res.error
                        : ExtractJsonError( res.body, wxString::FromUTF8( "绑定手机号失败，请检查验证码" ) );
        return out;
    }

    MiniJson root;
    if( !MiniJsonParser( res.body ).Parse( root ) || !ParseSessionPayload( root, out.session ) )
    {
        out.error = wxString::FromUTF8( "绑定响应解析失败，请重试" );
        return out;
    }

    out.ok = true;
    return out;
}


LANTU_LOGIN_RESULT LANTU_AUTH_MANAGER::LoginBySms( const wxString& aPhone, const wxString& aCode )
{
    LANTU_LOGIN_RESULT out;
    std::string        url  = std::string( GetApiBaseUrl().ToUTF8().data() ) + "/api/eda/auth/sms/login";
    std::string        body = "{\"phone\":\"" + EscapeJson( aPhone.ToUTF8().data() )
                              + "\",\"code\":\"" + EscapeJson( aCode.ToUTF8().data() ) + "\"}";

    LANTU_HTTP_RESULT res = HttpRequest( "POST", url, body, "application/json; charset=utf-8", false );
    if( !res.Ok() )
    {
        out.error = !res.error.IsEmpty()
                        ? res.error
                        : ExtractJsonError( res.body, wxString::FromUTF8( "登录失败，请检查手机号与验证码" ) );
        return out;
    }

    MiniJson root;
    if( !MiniJsonParser( res.body ).Parse( root ) || !ParseSessionPayload( root, out.session ) )
    {
        out.error = wxString::FromUTF8( "登录响应解析失败，请重试" );
        return out;
    }

    out.ok = true;
    return out;
}


LANTU_HTTP_RESULT LANTU_AUTH_MANAGER::HttpRequest(
        const std::string& aMethod,
        const std::string& aFullUrl,
        const std::string& aBody,
        const std::string& aContentType,
        bool               aWithAuth,
        const std::vector<std::pair<std::string, std::string>>& aExtraHeaders )
{
    LANTU_HTTP_RESULT result;

#ifdef _WIN32
    std::wstring wUrl = Utf8ToWide( aFullUrl );
    if( wUrl.empty() )
    {
        result.error = wxString::FromUTF8( "无效的请求地址" );
        return result;
    }

    URL_COMPONENTS urlComp{};
    urlComp.dwStructSize      = sizeof( urlComp );
    urlComp.dwSchemeLength    = static_cast<DWORD>( -1 );
    urlComp.dwHostNameLength  = static_cast<DWORD>( -1 );
    urlComp.dwUrlPathLength   = static_cast<DWORD>( -1 );
    urlComp.dwExtraInfoLength = static_cast<DWORD>( -1 );

    if( !WinHttpCrackUrl( wUrl.c_str(), static_cast<DWORD>( wUrl.size() ), 0, &urlComp ) )
    {
        result.error = wxString::FromUTF8( "解析服务器地址失败" );
        return result;
    }

    std::wstring host( urlComp.lpszHostName, urlComp.dwHostNameLength );
    std::wstring path( urlComp.lpszUrlPath, urlComp.dwUrlPathLength );
    if( urlComp.dwExtraInfoLength > 0 )
        path.append( urlComp.lpszExtraInfo, urlComp.dwExtraInfoLength );
    if( path.empty() )
        path = L"/";

    HINTERNET rawSession = WinHttpOpen( L"LantuEDA/1.0",
                                        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                        WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0 );
    if( !rawSession )
    {
        rawSession = WinHttpOpen( L"LantuEDA/1.0",
                                  WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, 0 );
    }
    if( !rawSession )
    {
        result.error = wxString::FromUTF8( "初始化系统网络组件失败" );
        return result;
    }
    WinHttpHandleGuard hSession( rawSession );

    WinHttpSetTimeouts( hSession.handle, 8000, 8000, 20000, 20000 );

    WinHttpHandleGuard hConnect( WinHttpConnect( hSession.handle, host.c_str(), urlComp.nPort, 0 ) );
    if( !hConnect.handle )
    {
        result.error = wxString::FromUTF8( "无法连接到蓝兔智营服务器，请检查网络" );
        return result;
    }

    DWORD        flags   = ( urlComp.nScheme == INTERNET_SCHEME_HTTPS ) ? WINHTTP_FLAG_SECURE : 0;
    std::wstring wMethod = Utf8ToWide( aMethod );

    WinHttpHandleGuard hRequest( WinHttpOpenRequest(
            hConnect.handle, wMethod.c_str(), path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags ) );
    if( !hRequest.handle )
    {
        result.error = wxString::FromUTF8( "创建网络请求失败" );
        return result;
    }

    std::wstring headers;
    if( !aContentType.empty() )
        headers += L"Content-Type: " + Utf8ToWide( aContentType ) + L"\r\n";

    if( aWithAuth && !m_session.token.IsEmpty() )
    {
        std::string bearer = std::string( m_session.token.ToUTF8().data() );
        headers += L"Authorization: Bearer " + Utf8ToWide( bearer ) + L"\r\n";
    }

    for( const auto& kv : aExtraHeaders )
        headers += Utf8ToWide( kv.first ) + L": " + Utf8ToWide( kv.second ) + L"\r\n";

    if( !headers.empty() )
    {
        WinHttpAddRequestHeaders( hRequest.handle, headers.c_str(),
                                  static_cast<DWORD>( headers.size() ),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE );
    }

    LPVOID sendData = aBody.empty() ? WINHTTP_NO_REQUEST_DATA
                                    : const_cast<char*>( aBody.data() );
    DWORD  sendLen  = static_cast<DWORD>( aBody.size() );

    if( !WinHttpSendRequest( hRequest.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                             sendData, sendLen, sendLen, 0 ) )
    {
        result.error = wxString::FromUTF8( "连接服务器失败，请检查网络连接或防火墙设置" );
        return result;
    }

    if( !WinHttpReceiveResponse( hRequest.handle, nullptr ) )
    {
        result.error = wxString::FromUTF8( "等待服务器响应超时，请稍后重试" );
        return result;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof( statusCode );
    if( WinHttpQueryHeaders( hRequest.handle,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX ) )
    {
        result.statusCode = static_cast<int>( statusCode );
    }

    for( ;; )
    {
        DWORD avail = 0;
        if( !WinHttpQueryDataAvailable( hRequest.handle, &avail ) || avail == 0 )
            break;

        size_t oldSize = result.body.size();
        result.body.resize( oldSize + avail );
        DWORD bytesRead = 0;
        if( !WinHttpReadData( hRequest.handle, &result.body[oldSize], avail, &bytesRead ) )
        {
            result.body.resize( oldSize );
            break;
        }
        result.body.resize( oldSize + bytesRead );
    }
#else
    result.error = wxString::FromUTF8( "当前仅在 Windows 平台启用 WinHTTP 客户端" );
#endif

    return result;
}
