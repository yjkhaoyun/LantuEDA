/*
 * LantuEDA Cloud Project Sync & Workspace Manager Implementation
 */

#include "lantu_cloud_manager.h"
#include "lantu_auth_manager.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>

#include <nlohmann/json.hpp>

#include <wx/dir.h>
#include <wx/filefn.h>
#include <wx/log.h>
#include <wx/utils.h>
#include <wx/wfstream.h>
#include <wx/zipstrm.h>

namespace
{

constexpr const char* kCloudMetaFileName = ".lantu_cloud.json";

// ============================================================================
// Self-contained RFC 1321 MD5 implementation (zero external library dependency)
// ============================================================================
class SimpleMd5
{
public:
    SimpleMd5() { Reset(); }

    void Reset()
    {
        m_count[0] = m_count[1] = 0;
        m_state[0] = 0x67452301;
        m_state[1] = 0xefcdab89;
        m_state[2] = 0x98badcfe;
        m_state[3] = 0x10325476;
    }

    void Update( const void* aData, size_t aLen )
    {
        const uint8_t* input = static_cast<const uint8_t*>( aData );
        uint32_t       idx   = static_cast<uint32_t>( ( m_count[0] >> 3 ) & 0x3F );

        uint32_t bitLen = static_cast<uint32_t>( aLen << 3 );
        m_count[0] += bitLen;
        if( m_count[0] < bitLen )
            m_count[1]++;
        m_count[1] += static_cast<uint32_t>( aLen >> 29 );

        uint32_t partLen = 64 - idx;
        size_t   i       = 0;

        if( aLen >= partLen )
        {
            std::memcpy( &m_buffer[idx], input, partLen );
            transform( m_buffer );

            for( i = partLen; i + 63 < aLen; i += 64 )
                transform( &input[i] );

            idx = 0;
        }

        if( i < aLen )
            std::memcpy( &m_buffer[idx], &input[i], aLen - i );
    }

    std::string FinalHex()
    {
        static const uint8_t kPadding[64] = { 0x80 };
        uint8_t              bits[8];
        encode( bits, m_count, 8 );

        uint32_t idx    = static_cast<uint32_t>( ( m_count[0] >> 3 ) & 0x3F );
        uint32_t padLen = ( idx < 56 ) ? ( 56 - idx ) : ( 120 - idx );
        Update( kPadding, padLen );
        Update( bits, 8 );

        uint8_t digest[16];
        encode( digest, m_state, 16 );

        char hex[33];
        for( int i = 0; i < 16; ++i )
            std::snprintf( hex + i * 2, 3, "%02x", digest[i] );
        hex[32] = '\0';
        return std::string( hex );
    }

private:
    uint32_t m_state[4]{};
    uint32_t m_count[2]{};
    uint8_t  m_buffer[64]{};

    static inline uint32_t rotl( uint32_t x, uint32_t n ) { return ( x << n ) | ( x >> ( 32 - n ) ); }
    static inline uint32_t F( uint32_t x, uint32_t y, uint32_t z ) { return ( x & y ) | ( ~x & z ); }
    static inline uint32_t G( uint32_t x, uint32_t y, uint32_t z ) { return ( x & z ) | ( y & ~z ); }
    static inline uint32_t H( uint32_t x, uint32_t y, uint32_t z ) { return x ^ y ^ z; }
    static inline uint32_t I( uint32_t x, uint32_t y, uint32_t z ) { return y ^ ( x | ~z ); }

    static void encode( uint8_t* aOut, const uint32_t* aIn, size_t aLen )
    {
        for( size_t i = 0, j = 0; j < aLen; ++i, j += 4 )
        {
            aOut[j]     = static_cast<uint8_t>( aIn[i] & 0xFF );
            aOut[j + 1] = static_cast<uint8_t>( ( aIn[i] >> 8 ) & 0xFF );
            aOut[j + 2] = static_cast<uint8_t>( ( aIn[i] >> 16 ) & 0xFF );
            aOut[j + 3] = static_cast<uint8_t>( ( aIn[i] >> 24 ) & 0xFF );
        }
    }

    static void decode( uint32_t* aOut, const uint8_t* aIn, size_t aLen )
    {
        for( size_t i = 0, j = 0; j < aLen; ++i, j += 4 )
        {
            aOut[i] = static_cast<uint32_t>( aIn[j] )
                      | ( static_cast<uint32_t>( aIn[j + 1] ) << 8 )
                      | ( static_cast<uint32_t>( aIn[j + 2] ) << 16 )
                      | ( static_cast<uint32_t>( aIn[j + 3] ) << 24 );
        }
    }

    void transform( const uint8_t aBlock[64] )
    {
        uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3];
        uint32_t x[16];
        decode( x, aBlock, 64 );

        static constexpr uint32_t kS[64] = {
            7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
            5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
            4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
            6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
        };

        static constexpr uint32_t kT[64] = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
        };

        for( uint32_t i = 0; i < 64; ++i )
        {
            uint32_t f = 0;
            uint32_t g = 0;
            if( i < 16 )
            {
                f = F( b, c, d );
                g = i;
            }
            else if( i < 32 )
            {
                f = G( b, c, d );
                g = ( 5 * i + 1 ) % 16;
            }
            else if( i < 48 )
            {
                f = H( b, c, d );
                g = ( 3 * i + 5 ) % 16;
            }
            else
            {
                f = I( b, c, d );
                g = ( 7 * i ) % 16;
            }

            uint32_t temp = d;
            d             = c;
            c             = b;
            b             = b + rotl( a + f + kT[i] + x[g], kS[i] );
            a             = temp;
        }

        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
    }
};

wxString JsonGetWxStr( const nlohmann::json& aObj, const char* aKey, const wxString& aDef = wxEmptyString )
{
    if( !aObj.is_object() || !aObj.contains( aKey ) || aObj[aKey].is_null() )
        return aDef;
    if( aObj[aKey].is_string() )
        return wxString::FromUTF8( aObj[aKey].get<std::string>().c_str() );
    return aDef;
}

int64_t JsonGetInt64( const nlohmann::json& aObj, const char* aKey, int64_t aDef = 0 )
{
    if( !aObj.is_object() || !aObj.contains( aKey ) || aObj[aKey].is_null() )
        return aDef;
    if( aObj[aKey].is_number_integer() )
        return aObj[aKey].get<int64_t>();
    if( aObj[aKey].is_number_float() )
        return static_cast<int64_t>( aObj[aKey].get<double>() );
    return aDef;
}

bool JsonGetBool( const nlohmann::json& aObj, const char* aKey, bool aDef = false )
{
    if( !aObj.is_object() || !aObj.contains( aKey ) || aObj[aKey].is_null() )
        return aDef;
    if( aObj[aKey].is_boolean() )
        return aObj[aKey].get<bool>();
    return aDef;
}

wxString ExtractServerError( const LANTU_HTTP_RESULT& aRes, const wxString& aFallback )
{
    if( !aRes.error.IsEmpty() )
        return aRes.error;

    try
    {
        auto j = nlohmann::json::parse( aRes.body );
        wxString err = JsonGetWxStr( j, "error" );
        if( err.IsEmpty() )
            err = JsonGetWxStr( j, "message" );
        if( !err.IsEmpty() )
            return err;
    }
    catch( ... )
    {
    }

    if( aRes.statusCode == 401 )
        return wxString::FromUTF8( "登录已过期，请重新登录蓝兔智营账号" );

    return aFallback;
}

LANTU_CLOUD_PROJECT ParseProjectDto( const nlohmann::json& aObj )
{
    LANTU_CLOUD_PROJECT p;
    p.id           = JsonGetInt64( aObj, "id", 0 );
    p.projectUuid  = JsonGetWxStr( aObj, "projectUuid" );
    p.projectName  = JsonGetWxStr( aObj, "projectName" );
    p.description  = JsonGetWxStr( aObj, "description" );
    p.layers       = static_cast<int>( JsonGetInt64( aObj, "layers", 2 ) );
    p.boardSize    = JsonGetWxStr( aObj, "boardSize" );
    p.version      = static_cast<int>( JsonGetInt64( aObj, "version", 0 ) );
    p.fileSize     = JsonGetInt64( aObj, "fileSize", 0 );
    p.fileMd5      = JsonGetWxStr( aObj, "fileMd5" );
    p.hasCloudFile = JsonGetBool( aObj, "hasCloudFile", false );
    p.lastSyncTime = JsonGetWxStr( aObj, "lastSyncTime" );
    p.createTime   = JsonGetWxStr( aObj, "createTime" );
    p.updateTime   = JsonGetWxStr( aObj, "updateTime" );
    return p;
}

} // namespace


LANTU_CLOUD_MANAGER& LANTU_CLOUD_MANAGER::Instance()
{
    static LANTU_CLOUD_MANAGER s_instance;
    return s_instance;
}


int LANTU_CLOUD_MANAGER::GetAutoSyncIntervalMs()
{
    wxString envMin;
    if( wxGetEnv( wxS( "LANTU_AUTOSYNC_MINUTES" ), &envMin ) && !envMin.IsEmpty() )
    {
        long mins = 0;
        if( envMin.ToLong( &mins ) && mins >= 1 && mins <= 240 )
            return static_cast<int>( mins * 60 * 1000 );
    }
    // 默认 30 分钟自动静默同步一次
    return 30 * 60 * 1000;
}


wxString LANTU_CLOUD_MANAGER::FormatFileSize( int64_t aBytes )
{
    if( aBytes <= 0 )
        return wxS( "0 B" );
    if( aBytes < 1024 )
        return wxString::Format( wxS( "%lld B" ), static_cast<long long>( aBytes ) );
    if( aBytes < 1024 * 1024 )
        return wxString::Format( wxS( "%.1f KB" ), static_cast<double>( aBytes ) / 1024.0 );
    return wxString::Format( wxS( "%.2f MB" ), static_cast<double>( aBytes ) / ( 1024.0 * 1024.0 ) );
}


bool LANTU_CLOUD_MANAGER::ValidateProjectName( const wxString& aName, wxString& aOutError )
{
    wxString trimmed = aName.Strip( wxString::both );
    if( trimmed.IsEmpty() )
    {
        aOutError = wxString::FromUTF8( "项目名称不能为空" );
        return false;
    }
    if( trimmed.Length() > 80 )
    {
        aOutError = wxString::FromUTF8( "项目名称不能超过 80 个字符" );
        return false;
    }
    static const wxString kIllegal = wxS( "\\/:*?\"<>|" );
    for( wxUniChar ch : trimmed )
    {
        if( kIllegal.Find( ch ) != wxNOT_FOUND )
        {
            aOutError = wxString::FromUTF8( "项目名称不能包含 \\ / : * ? \" < > | 等特殊字符" );
            return false;
        }
    }
    if( trimmed == wxS( "." ) || trimmed == wxS( ".." ) )
    {
        aOutError = wxString::FromUTF8( "项目名称不合法" );
        return false;
    }
    return true;
}


wxString LANTU_CLOUD_MANAGER::GetUserWorkspaceDir() const
{
    int64_t  uid = LANTU_AUTH_MANAGER::Instance().GetSession().user.id;
    wxString sub = wxString::Format( wxS( "u_%lld" ), static_cast<long long>( uid ) );

    wxFileName fn( LANTU_AUTH_MANAGER::Instance().GetWorkspaceRootDir(), wxEmptyString );
    fn.AppendDir( sub );
    wxString dir = fn.GetPath();
    if( !wxDirExists( dir ) )
        wxFileName::Mkdir( dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
    return dir;
}


wxString LANTU_CLOUD_MANAGER::GetProjectDir( const wxString& aProjectUuid ) const
{
    wxFileName fn( GetUserWorkspaceDir(), wxEmptyString );
    fn.AppendDir( aProjectUuid );
    wxString dir = fn.GetPath();
    if( !wxDirExists( dir ) )
        wxFileName::Mkdir( dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
    return dir;
}


bool LANTU_CLOUD_MANAGER::ReadProjectMeta( const wxString& aProjectDir, LANTU_CLOUD_LOCAL_META& aOutMeta ) const
{
    aOutMeta = LANTU_CLOUD_LOCAL_META();
    if( aProjectDir.IsEmpty() )
        return false;

    wxFileName metaFn( aProjectDir, wxString::FromUTF8( kCloudMetaFileName ) );
    if( !metaFn.FileExists() )
        return false;

    std::filesystem::path fsPath( metaFn.GetFullPath().ToStdWstring() );
    std::ifstream         ifs( fsPath, std::ios::binary );
    if( !ifs.is_open() )
        return false;

    try
    {
        nlohmann::json j;
        ifs >> j;
        aOutMeta.userId        = JsonGetInt64( j, "userId", 0 );
        aOutMeta.projectUuid   = JsonGetWxStr( j, "projectUuid" );
        aOutMeta.projectName   = JsonGetWxStr( j, "projectName" );
        aOutMeta.syncedVersion = static_cast<int>( JsonGetInt64( j, "syncedVersion", 0 ) );
        aOutMeta.syncedMd5     = JsonGetWxStr( j, "syncedMd5" );
        return aOutMeta.IsValid();
    }
    catch( ... )
    {
        return false;
    }
}


bool LANTU_CLOUD_MANAGER::WriteProjectMeta( const wxString& aProjectDir, const LANTU_CLOUD_LOCAL_META& aMeta ) const
{
    if( aProjectDir.IsEmpty() || !aMeta.IsValid() )
        return false;

    if( !wxDirExists( aProjectDir ) )
        wxFileName::Mkdir( aProjectDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );

    wxFileName metaFn( aProjectDir, wxString::FromUTF8( kCloudMetaFileName ) );

    nlohmann::json j;
    j["userId"]        = aMeta.userId;
    j["projectUuid"]   = std::string( aMeta.projectUuid.ToUTF8().data() );
    j["projectName"]   = std::string( aMeta.projectName.ToUTF8().data() );
    j["syncedVersion"] = aMeta.syncedVersion;
    j["syncedMd5"]     = std::string( aMeta.syncedMd5.ToUTF8().data() );

    std::filesystem::path fsPath( metaFn.GetFullPath().ToStdWstring() );
    std::ofstream         ofs( fsPath, std::ios::binary | std::ios::trunc );
    if( !ofs.is_open() )
        return false;

    std::string serialized = j.dump( 2 );
    ofs.write( serialized.data(), static_cast<std::streamsize>( serialized.size() ) );
    return ofs.good();
}


wxFileName LANTU_CLOUD_MANAGER::FindOrBuildProjectFile( const wxString& aProjectDir,
                                                        const wxString& aProjectName ) const
{
    wxFileName preferred( aProjectDir, aProjectName, wxS( "kicad_pro" ) );
    if( preferred.FileExists() )
        return preferred;

    if( wxDirExists( aProjectDir ) )
    {
        wxDir    dir( aProjectDir );
        wxString fname;
        if( dir.IsOpened() && dir.GetFirst( &fname, wxS( "*.kicad_pro" ), wxDIR_FILES ) )
            return wxFileName( aProjectDir, fname );

        if( dir.IsOpened() && dir.GetFirst( &fname, wxS( "*.pro" ), wxDIR_FILES ) )
            return wxFileName( aProjectDir, fname );
    }

    return preferred;
}


bool LANTU_CLOUD_MANAGER::FetchProjectList( std::vector<LANTU_CLOUD_PROJECT>& aOutList, wxString& aOutError )
{
    aOutList.clear();
    aOutError.Clear();

    if( !LANTU_AUTH_MANAGER::Instance().IsLoggedIn() )
    {
        aOutError = wxString::FromUTF8( "当前未登录" );
        return false;
    }

    std::string url = std::string( LANTU_AUTH_MANAGER::Instance().GetApiBaseUrl().ToUTF8().data() )
                      + "/api/eda/projects/list";
    LANTU_HTTP_RESULT res = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "GET", url, "", "application/json", true );

    if( !res.Ok() )
    {
        aOutError = ExtractServerError( res, wxString::FromUTF8( "获取云端项目列表失败" ) );
        return false;
    }

    try
    {
        auto root = nlohmann::json::parse( res.body );
        if( root.contains( "projects" ) && root["projects"].is_array() )
        {
            for( const auto& item : root["projects"] )
            {
                if( item.is_object() )
                    aOutList.push_back( ParseProjectDto( item ) );
            }
        }
        return true;
    }
    catch( ... )
    {
        aOutError = wxString::FromUTF8( "解析云端项目列表响应失败" );
        return false;
    }
}


bool LANTU_CLOUD_MANAGER::CreateCloudProject( const wxString& aProjectName,
                                              const wxString& aDescription,
                                              int aLayers,
                                              LANTU_CLOUD_PROJECT& aOutProject,
                                              wxString& aOutError )
{
    aOutError.Clear();
    if( !ValidateProjectName( aProjectName, aOutError ) )
        return false;

    nlohmann::json payload;
    payload["projectName"] = std::string( aProjectName.Strip( wxString::both ).ToUTF8().data() );
    payload["description"] = std::string( aDescription.Strip( wxString::both ).ToUTF8().data() );
    payload["layers"]      = aLayers > 0 ? aLayers : 2;

    std::string url = std::string( LANTU_AUTH_MANAGER::Instance().GetApiBaseUrl().ToUTF8().data() )
                      + "/api/eda/projects/create";
    LANTU_HTTP_RESULT res = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "POST", url, payload.dump(), "application/json; charset=utf-8", true );

    if( !res.Ok() )
    {
        aOutError = ExtractServerError( res, wxString::FromUTF8( "创建云端项目失败" ) );
        return false;
    }

    try
    {
        auto root   = nlohmann::json::parse( res.body );
        aOutProject = ParseProjectDto( root );
        if( aOutProject.projectUuid.IsEmpty() )
        {
            aOutError = wxString::FromUTF8( "服务端未返回有效的项目 UUID" );
            return false;
        }
        return true;
    }
    catch( ... )
    {
        aOutError = wxString::FromUTF8( "解析新建项目响应失败" );
        return false;
    }
}


bool LANTU_CLOUD_MANAGER::RenameCloudProject( const wxString& aProjectUuid,
                                              const wxString& aNewName,
                                              LANTU_CLOUD_PROJECT& aOutProject,
                                              wxString& aOutError )
{
    aOutError.Clear();
    if( !ValidateProjectName( aNewName, aOutError ) )
        return false;

    nlohmann::json payload;
    payload["projectName"] = std::string( aNewName.Strip( wxString::both ).ToUTF8().data() );

    std::string url = std::string( LANTU_AUTH_MANAGER::Instance().GetApiBaseUrl().ToUTF8().data() )
                      + "/api/eda/projects/"
                      + std::string( aProjectUuid.ToUTF8().data() )
                      + "/rename";
    LANTU_HTTP_RESULT res = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "PUT", url, payload.dump(), "application/json; charset=utf-8", true );

    if( !res.Ok() )
    {
        aOutError = ExtractServerError( res, wxString::FromUTF8( "重命名云端项目失败" ) );
        return false;
    }

    try
    {
        aOutProject = ParseProjectDto( nlohmann::json::parse( res.body ) );

        // Update local metadata name if workspace folder exists
        wxString               projDir = GetProjectDir( aProjectUuid );
        LANTU_CLOUD_LOCAL_META meta;
        if( ReadProjectMeta( projDir, meta ) )
        {
            meta.projectName = aOutProject.projectName;
            WriteProjectMeta( projDir, meta );
        }
        return true;
    }
    catch( ... )
    {
        aOutError = wxString::FromUTF8( "解析重命名响应失败" );
        return false;
    }
}


bool LANTU_CLOUD_MANAGER::DeleteCloudProject( const wxString& aProjectUuid, wxString& aOutError )
{
    aOutError.Clear();

    std::string url = std::string( LANTU_AUTH_MANAGER::Instance().GetApiBaseUrl().ToUTF8().data() )
                      + "/api/eda/projects/"
                      + std::string( aProjectUuid.ToUTF8().data() );
    LANTU_HTTP_RESULT res = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "DELETE", url, "", "application/json", true );

    if( !res.Ok() )
    {
        aOutError = ExtractServerError( res, wxString::FromUTF8( "删除云端项目失败" ) );
        return false;
    }

    return true;
}


bool LANTU_CLOUD_MANAGER::shouldSkipPath( const wxString& aRelUnixPath,
                                          const wxString& aFileName,
                                          bool aIsDir )
{
    wxString lowerName = aFileName.Lower();
    wxString lowerRel  = aRelUnixPath.Lower();

    if( aIsDir )
    {
        if( lowerName == wxS( ".history" ) || lowerName == wxS( ".git" )
            || lowerName.EndsWith( wxS( "-backups" ) ) )
            return true;
        return false;
    }

    if( lowerName == wxString::FromUTF8( kCloudMetaFileName )
        || lowerName == wxS( "fp-info-cache" )
        || lowerName == wxS( "sym-lib-table.bak" )
        || lowerName == wxS( "fp-lib-table.bak" )
        || lowerName.EndsWith( wxS( ".lck" ) )
        || lowerName.EndsWith( wxS( ".bak" ) )
        || lowerName.StartsWith( wxS( "~" ) )
        || lowerName.StartsWith( wxS( "_autosave-" ) ) )
    {
        return true;
    }

    if( lowerRel.Contains( wxS( "/.history/" ) ) || lowerRel.Contains( wxS( "/.git/" ) ) )
        return true;

    return false;
}


void LANTU_CLOUD_MANAGER::collectProjectFiles( const wxString& aRootDir,
                                               const wxString& aCurrDir,
                                               const wxString& aRelPrefix,
                                               std::vector<PackFileEntry>& aOutFiles )
{
    wxDir dir( aCurrDir );
    if( !dir.IsOpened() )
        return;

    wxString entryName;
    bool     cont = dir.GetFirst( &entryName, wxEmptyString, wxDIR_FILES | wxDIR_DIRS | wxDIR_HIDDEN );
    while( cont )
    {
        if( entryName != wxS( "." ) && entryName != wxS( ".." ) )
        {
            wxFileName fullFn( aCurrDir, entryName );
            wxString   fullPath = fullFn.GetFullPath();
            bool       isDir    = wxDirExists( fullPath );
            wxString   relPath  = aRelPrefix.IsEmpty() ? entryName : ( aRelPrefix + wxS( "/" ) + entryName );

            if( !shouldSkipPath( relPath, entryName, isDir ) )
            {
                if( isDir )
                {
                    collectProjectFiles( aRootDir, fullPath, relPath, aOutFiles );
                }
                else
                {
                    aOutFiles.push_back( PackFileEntry{ fullPath, relPath } );
                }
            }
        }
        cont = dir.GetNext( &entryName );
    }
}


std::string LANTU_CLOUD_MANAGER::computeDeterministicMd5( const std::vector<PackFileEntry>& aFiles )
{
    SimpleMd5 md5;
    std::array<char, 65536> buf{};

    for( const PackFileEntry& entry : aFiles )
    {
        std::string relUtf8( entry.relUnixPath.ToUTF8().data() );
        md5.Update( relUtf8.data(), relUtf8.size() );
        const char sep = '\0';
        md5.Update( &sep, 1 );

        std::filesystem::path fsPath( entry.fullPath.ToStdWstring() );
        std::ifstream         ifs( fsPath, std::ios::binary );
        while( ifs.good() )
        {
            ifs.read( buf.data(), static_cast<std::streamsize>( buf.size() ) );
            std::streamsize n = ifs.gcount();
            if( n > 0 )
                md5.Update( buf.data(), static_cast<size_t>( n ) );
        }
        md5.Update( &sep, 1 );
    }

    return md5.FinalHex();
}


bool LANTU_CLOUD_MANAGER::createZipArchive( const std::vector<PackFileEntry>& aFiles,
                                            const wxString& aZipPath,
                                            wxString& aOutError )
{
    wxLogNull           suppressLogs;
    wxFFileOutputStream outStream( aZipPath );
    if( !outStream.IsOk() )
    {
        aOutError = wxString::FromUTF8( "无法创建临时工程压缩包" );
        return false;
    }

    wxZipOutputStream zipOut( outStream, -1, wxConvUTF8 );

    for( const PackFileEntry& f : aFiles )
    {
        wxZipEntry* zipEntry = new wxZipEntry( f.relUnixPath );
        zipEntry->SetMethod( wxZIP_METHOD_DEFLATE );

        if( !zipOut.PutNextEntry( zipEntry ) )
        {
            aOutError = wxString::FromUTF8( "写入工程压缩包条目失败" );
            return false;
        }

        wxFFileInputStream inStream( f.fullPath );
        if( inStream.IsOk() )
            zipOut.Write( inStream );
    }

    if( !zipOut.Close() )
    {
        aOutError = wxString::FromUTF8( "封装工程压缩包失败" );
        return false;
    }

    return true;
}


void LANTU_CLOUD_MANAGER::cleanLocalProjectFilesForExtract( const wxString& aProjectDir )
{
    if( !wxDirExists( aProjectDir ) )
        return;

    std::error_code       ec;
    std::filesystem::path rootPath( aProjectDir.ToStdWstring() );
    for( const auto& entry : std::filesystem::directory_iterator( rootPath, ec ) )
    {
        std::string fname = entry.path().filename().string();
        if( fname == kCloudMetaFileName || fname == ".history" )
            continue;
        std::filesystem::remove_all( entry.path(), ec );
    }
}


bool LANTU_CLOUD_MANAGER::extractZipArchive( const wxString& aZipPath,
                                             const wxString& aDestDir,
                                             wxString& aOutError )
{
    wxLogNull          suppressLogs;
    wxFFileInputStream inStream( aZipPath );
    if( !inStream.IsOk() )
    {
        aOutError = wxString::FromUTF8( "无法读取下载的云端工程压缩包" );
        return false;
    }

    if( !wxDirExists( aDestDir ) )
        wxFileName::Mkdir( aDestDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );

    wxZipInputStream            zipIn( inStream, wxConvUTF8 );
    std::unique_ptr<wxZipEntry> entry;

    while( true )
    {
        entry.reset( zipIn.GetNextEntry() );
        if( !entry )
            break;

        wxString relName = entry->GetName( wxPATH_UNIX );
        relName.Replace( wxS( "\\" ), wxS( "/" ) );

        // Zip-Slip 安全防护
        if( relName.IsEmpty() || relName.StartsWith( wxS( "/" ) ) || relName.Contains( wxS( ".." ) )
            || relName.Contains( wxS( ":" ) ) )
        {
            continue;
        }

        bool isDir = entry->IsDir() || relName.EndsWith( wxS( "/" ) );
        while( relName.EndsWith( wxS( "/" ) ) )
            relName.RemoveLast();
        if( relName.IsEmpty() )
            continue;

        wxArrayString parts = wxSplit( relName, wxS( '/' ) );
        wxFileName    outFn( aDestDir, wxEmptyString );

        if( isDir )
        {
            for( const wxString& part : parts )
            {
                if( !part.IsEmpty() )
                    outFn.AppendDir( part );
            }
            wxFileName::Mkdir( outFn.GetPath(), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );
            continue;
        }

        for( size_t i = 0; i + 1 < parts.size(); ++i )
        {
            if( !parts[i].IsEmpty() )
                outFn.AppendDir( parts[i] );
        }
        outFn.SetFullName( parts.Last() );

        wxString parentDir = outFn.GetPath();
        if( !wxDirExists( parentDir ) )
            wxFileName::Mkdir( parentDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL );

        wxFFileOutputStream outFile( outFn.GetFullPath() );
        if( !outFile.IsOk() )
        {
            aOutError = wxString::Format( wxString::FromUTF8( "解压文件失败：%s" ), relName );
            return false;
        }
        zipIn.Read( outFile );
    }

    return true;
}


bool LANTU_CLOUD_MANAGER::DownloadAndPrepareProject( const LANTU_CLOUD_PROJECT& aProject,
                                                     wxFileName& aOutProFile,
                                                     bool& aOutNeedsInitStubs,
                                                     wxString& aOutError )
{
    aOutNeedsInitStubs = false;
    aOutError.Clear();

    wxString projDir = GetProjectDir( aProject.projectUuid );

    // 1. 请求服务端最新的版本与 5 分钟私有临时下载链接
    std::string url = std::string( LANTU_AUTH_MANAGER::Instance().GetApiBaseUrl().ToUTF8().data() )
                      + "/api/eda/projects/"
                      + std::string( aProject.projectUuid.ToUTF8().data() )
                      + "/download-url";

    LANTU_HTTP_RESULT res = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "GET", url, "", "application/json", true );

    if( !res.Ok() )
    {
        aOutError = ExtractServerError( res, wxString::FromUTF8( "获取云端项目下载链接失败" ) );
        return false;
    }

    bool     hasCloudFile = false;
    int      remoteVer    = 0;
    wxString remoteMd5;
    wxString remoteName   = aProject.projectName;
    wxString downloadUrl;

    try
    {
        auto root    = nlohmann::json::parse( res.body );
        hasCloudFile = JsonGetBool( root, "hasCloudFile", false );
        remoteVer    = static_cast<int>( JsonGetInt64( root, "version", 0 ) );
        remoteMd5    = JsonGetWxStr( root, "fileMd5" );
        wxString rn  = JsonGetWxStr( root, "projectName" );
        if( !rn.IsEmpty() )
            remoteName = rn;
        downloadUrl  = JsonGetWxStr( root, "downloadUrl" );
    }
    catch( ... )
    {
        aOutError = wxString::FromUTF8( "解析云端项目下载响应失败" );
        return false;
    }

    // 2. 比对本地缓存版本：若本地已是最新且 .kicad_pro 存在，直接秒开免下载
    LANTU_CLOUD_LOCAL_META localMeta;
    bool                   hasMeta = ReadProjectMeta( projDir, localMeta );
    wxFileName             existingPro = FindOrBuildProjectFile( projDir, remoteName );

    if( !hasCloudFile )
    {
        aOutProFile        = existingPro;
        aOutNeedsInitStubs = !existingPro.FileExists();

        LANTU_CLOUD_LOCAL_META meta;
        meta.userId        = LANTU_AUTH_MANAGER::Instance().GetSession().user.id;
        meta.projectUuid   = aProject.projectUuid;
        meta.projectName   = remoteName;
        meta.syncedVersion = remoteVer;
        meta.syncedMd5     = remoteMd5;
        WriteProjectMeta( projDir, meta );
        return true;
    }

    bool localUpToDate = hasMeta
                         && existingPro.FileExists()
                         && localMeta.syncedVersion >= remoteVer
                         && ( remoteMd5.IsEmpty() || localMeta.syncedMd5.CmpNoCase( remoteMd5 ) == 0 );

    if( localUpToDate )
    {
        aOutProFile = existingPro;
        return true;
    }

    // 3. 本地缺失或云端有更新（如换了电脑）：通过 5 分钟预签名链接直下 OSS 私有压缩包
    if( downloadUrl.IsEmpty() )
    {
        aOutError = wxString::FromUTF8( "服务端未返回云端工程下载地址" );
        return false;
    }

    LANTU_HTTP_RESULT dlRes = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "GET", std::string( downloadUrl.ToUTF8().data() ), "", "", false );
    if( !dlRes.Ok() || dlRes.body.empty() )
    {
        aOutError = !dlRes.error.IsEmpty()
                        ? dlRes.error
                        : wxString::FromUTF8( "从阿里云 OSS 下载云端工程失败，请重试" );
        return false;
    }

    wxFileName tempZipFn( LANTU_AUTH_MANAGER::Instance().GetDataDir(),
                          wxS( "dl_" ) + aProject.projectUuid + wxS( ".zip" ) );
    {
        std::filesystem::path zipFsPath( tempZipFn.GetFullPath().ToStdWstring() );
        std::ofstream         ofs( zipFsPath, std::ios::binary | std::ios::trunc );
        if( !ofs.is_open() )
        {
            aOutError = wxString::FromUTF8( "无法写入本地临时下载文件" );
            return false;
        }
        ofs.write( dlRes.body.data(), static_cast<std::streamsize>( dlRes.body.size() ) );
        if( !ofs.good() )
        {
            aOutError = wxString::FromUTF8( "写入下载压缩包失败，请检查磁盘空间" );
            return false;
        }
    }

    cleanLocalProjectFilesForExtract( projDir );

    bool extracted = extractZipArchive( tempZipFn.GetFullPath(), projDir, aOutError );
    wxRemoveFile( tempZipFn.GetFullPath() );
    if( !extracted )
        return false;

    aOutProFile        = FindOrBuildProjectFile( projDir, remoteName );
    aOutNeedsInitStubs = !aOutProFile.FileExists();

    LANTU_CLOUD_LOCAL_META newMeta;
    newMeta.userId        = LANTU_AUTH_MANAGER::Instance().GetSession().user.id;
    newMeta.projectUuid   = aProject.projectUuid;
    newMeta.projectName   = remoteName;
    newMeta.syncedVersion = remoteVer;
    newMeta.syncedMd5     = remoteMd5;
    WriteProjectMeta( projDir, newMeta );

    return true;
}


bool LANTU_CLOUD_MANAGER::SyncProjectDirToCloud( const wxString& aProjectDir,
                                                 const wxString& aProjectUuid,
                                                 const wxString& aProjectName,
                                                 bool& aOutSkipped,
                                                 int& aOutNewVersion,
                                                 wxString& aOutError )
{
    aOutSkipped    = false;
    aOutNewVersion = 0;
    aOutError.Clear();

    if( !LANTU_AUTH_MANAGER::Instance().IsLoggedIn() )
    {
        aOutError = wxString::FromUTF8( "未登录，无法同步到云端" );
        return false;
    }

    if( !wxDirExists( aProjectDir ) || aProjectUuid.IsEmpty() )
    {
        aOutError = wxString::FromUTF8( "本地工程目录无效" );
        return false;
    }

    // 1. 收集有效工程文件并按路径稳定排序
    std::vector<PackFileEntry> files;
    collectProjectFiles( aProjectDir, aProjectDir, wxEmptyString, files );
    if( files.empty() )
    {
        aOutSkipped = true;
        return true;
    }

    std::sort( files.begin(), files.end(),
               []( const PackFileEntry& a, const PackFileEntry& b )
               {
                   return a.relUnixPath < b.relUnixPath;
               } );

    // 2. 计算确定性内容 MD5（内容未改动时，半小时自动保存直接跳过上传，零流量）
    std::string contentMd5 = computeDeterministicMd5( files );

    // 3. 向后端申请 OSS 私有上传预签名链接
    nlohmann::json reqBody;
    reqBody["fileMd5"] = contentMd5;

    std::string apiBase = std::string( LANTU_AUTH_MANAGER::Instance().GetApiBaseUrl().ToUTF8().data() );
    std::string uuidStr = std::string( aProjectUuid.ToUTF8().data() );

    LANTU_HTTP_RESULT signRes = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "POST",
            apiBase + "/api/eda/projects/" + uuidStr + "/upload-url",
            reqBody.dump(),
            "application/json; charset=utf-8",
            true );

    if( !signRes.Ok() )
    {
        aOutError = ExtractServerError( signRes, wxString::FromUTF8( "获取云端上传凭证失败" ) );
        return false;
    }

    bool        skipUpload = false;
    std::string uploadUrl;
    std::string ossObjectKey;
    int         existingVer = 0;
    std::vector<std::pair<std::string, std::string>> putHeaders;

    try
    {
        auto j      = nlohmann::json::parse( signRes.body );
        skipUpload  = JsonGetBool( j, "skipUpload", false );
        existingVer = static_cast<int>( JsonGetInt64( j, "version", 0 ) );

        if( skipUpload )
        {
            aOutSkipped    = true;
            aOutNewVersion = existingVer;

            LANTU_CLOUD_LOCAL_META meta;
            ReadProjectMeta( aProjectDir, meta );
            meta.userId        = LANTU_AUTH_MANAGER::Instance().GetSession().user.id;
            meta.projectUuid   = aProjectUuid;
            meta.projectName   = aProjectName;
            meta.syncedVersion = existingVer;
            meta.syncedMd5     = wxString::FromUTF8( contentMd5.c_str() );
            WriteProjectMeta( aProjectDir, meta );
            return true;
        }

        uploadUrl    = j.value( "uploadUrl", "" );
        ossObjectKey = j.value( "ossObjectKey", "" );

        if( j.contains( "requiredHeaders" ) && j["requiredHeaders"].is_object() )
        {
            for( auto it = j["requiredHeaders"].begin(); it != j["requiredHeaders"].end(); ++it )
            {
                if( it.key() != "Content-Type" && it.value().is_string() )
                    putHeaders.emplace_back( it.key(), it.value().get<std::string>() );
            }
        }
    }
    catch( ... )
    {
        aOutError = wxString::FromUTF8( "解析云端上传凭证失败" );
        return false;
    }

    if( uploadUrl.empty() || ossObjectKey.empty() )
    {
        aOutError = wxString::FromUTF8( "服务端返回的上传地址无效" );
        return false;
    }

    // Ensure private ACL header is always present
    bool hasAcl = false;
    for( const auto& kv : putHeaders )
    {
        if( kv.first == "x-oss-object-acl" )
            hasAcl = true;
    }
    if( !hasAcl )
        putHeaders.emplace_back( "x-oss-object-acl", "private" );

    // 4. 打包工程为临时 ZIP
    wxFileName tempZipFn( LANTU_AUTH_MANAGER::Instance().GetDataDir(),
                          wxS( "up_" ) + aProjectUuid + wxS( ".zip" ) );
    if( !createZipArchive( files, tempZipFn.GetFullPath(), aOutError ) )
    {
        wxRemoveFile( tempZipFn.GetFullPath() );
        return false;
    }

    std::string zipBytes;
    {
        std::filesystem::path zipFsPath( tempZipFn.GetFullPath().ToStdWstring() );
        std::ifstream         ifs( zipFsPath, std::ios::binary );
        if( !ifs.is_open() )
        {
            wxRemoveFile( tempZipFn.GetFullPath() );
            aOutError = wxString::FromUTF8( "无法读取临时工程压缩包" );
            return false;
        }
        zipBytes.assign( ( std::istreambuf_iterator<char>( ifs ) ), std::istreambuf_iterator<char>() );
    }
    wxRemoveFile( tempZipFn.GetFullPath() );

    // 5. 直传至阿里云 OSS（不携带 JWT，附带 x-oss-object-acl: private）
    LANTU_HTTP_RESULT putRes = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "PUT", uploadUrl, zipBytes, "application/octet-stream", false, putHeaders );

    if( !putRes.Ok() )
    {
        aOutError = !putRes.error.IsEmpty()
                        ? putRes.error
                        : wxString::Format( wxString::FromUTF8( "上传至阿里云 OSS 失败 (HTTP %d)" ),
                                            putRes.statusCode );
        return false;
    }

    // 6. 通知后端 commit：二次锁定私有 ACL 并递增 MySQL 版本号
    nlohmann::json commitBody;
    commitBody["ossObjectKey"] = ossObjectKey;
    commitBody["fileMd5"]      = contentMd5;

    LANTU_HTTP_RESULT commitRes = LANTU_AUTH_MANAGER::Instance().HttpRequest(
            "POST",
            apiBase + "/api/eda/projects/" + uuidStr + "/commit",
            commitBody.dump(),
            "application/json; charset=utf-8",
            true );

    if( !commitRes.Ok() )
    {
        aOutError = ExtractServerError( commitRes, wxString::FromUTF8( "提交云端版本记录失败" ) );
        return false;
    }

    int newVersion = existingVer + 1;
    try
    {
        auto cj    = nlohmann::json::parse( commitRes.body );
        newVersion = static_cast<int>( JsonGetInt64( cj, "version", newVersion ) );
    }
    catch( ... )
    {
    }

    aOutNewVersion = newVersion;

    LANTU_CLOUD_LOCAL_META meta;
    meta.userId        = LANTU_AUTH_MANAGER::Instance().GetSession().user.id;
    meta.projectUuid   = aProjectUuid;
    meta.projectName   = aProjectName;
    meta.syncedVersion = newVersion;
    meta.syncedMd5     = wxString::FromUTF8( contentMd5.c_str() );
    WriteProjectMeta( aProjectDir, meta );

    return true;
}


bool LANTU_CLOUD_MANAGER::ExportProjectToZip( const wxString& aProjectDir,
                                              const wxString& aDestZipPath,
                                              wxString& aOutError )
{
    aOutError.Clear();
    std::vector<PackFileEntry> files;
    collectProjectFiles( aProjectDir, aProjectDir, wxEmptyString, files );
    if( files.empty() )
    {
        aOutError = wxString::FromUTF8( "当前工程目录内没有可导出的文件" );
        return false;
    }

    std::sort( files.begin(), files.end(),
               []( const PackFileEntry& a, const PackFileEntry& b )
               {
                   return a.relUnixPath < b.relUnixPath;
               } );

    return createZipArchive( files, aDestZipPath, aOutError );
}
