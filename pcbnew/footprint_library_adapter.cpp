/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <footprint_library_adapter.h>

#include <chrono>
#include <env_vars.h>
#include <footprint_info_impl.h>
#include <thread_pool.h>
#include <trace_helpers.h>
#include <footprint.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <pad.h>
#include <magic_enum.hpp>
#include <wx/filename.h>
#include <wx/hash.h>
#include <wx/log.h>
#include <wx/utils.h>

using namespace std::chrono_literals;

// ============================================================================
// LantuEDA: 客户端 3D 模型视觉偏移自动校准引擎（仅改 FP_3DMODEL::m_Offset，绝不动焊盘与贴片坐标）
// ============================================================================
namespace
{

struct LANTU_STEP_VERTEX_CACHE
{
    std::uintmax_t        fileSize = 0;
    long long             mtimeTick = 0;
    std::vector<VECTOR3D> vertices;
};

static std::mutex                                                  s_lantuStepCacheMutex;
static std::unordered_map<std::string, LANTU_STEP_VERTEX_CACHE>    s_lantuStepVertexCache;


static bool lantuParseDoubleAscii( const char* aBegin, const char* aEnd, double& aOutVal )
{
    while( aBegin < aEnd && ( *aBegin == ' ' || *aBegin == '\t' || *aBegin == '\r' || *aBegin == '\n' ) )
        ++aBegin;

    while( aEnd > aBegin && ( aEnd[-1] == ' ' || aEnd[-1] == '\t' || aEnd[-1] == '\r' || aEnd[-1] == '\n' ) )
        --aEnd;

    if( aBegin >= aEnd )
        return false;

    std::string buf( aBegin, static_cast<size_t>( aEnd - aBegin ) );
    char*       parseEnd = nullptr;
    double      val      = std::strtod( buf.c_str(), &parseEnd );

    if( parseEnd == buf.c_str() || !std::isfinite( val ) )
        return false;

    aOutVal = val;
    return true;
}


static bool lantuLoadStepVertices( const wxString& aStepPath, std::vector<VECTOR3D>& aOutVertices )
{
    aOutVertices.clear();

    if( aStepPath.IsEmpty() )
        return false;

    std::error_code ec;
#ifdef _WIN32
    std::filesystem::path fsPath( aStepPath.wc_str() );
#else
    std::filesystem::path fsPath( aStepPath.ToUTF8().data() );
#endif

    if( !std::filesystem::is_regular_file( fsPath, ec ) || ec )
        return false;

    const std::uintmax_t fsize = std::filesystem::file_size( fsPath, ec );
    if( ec || fsize == 0 || fsize > 64ULL * 1024ULL * 1024ULL )
        return false;

    const auto      ftime     = std::filesystem::last_write_time( fsPath, ec );
    const long long mtimeTick = ec ? 0LL : static_cast<long long>( ftime.time_since_epoch().count() );
    const std::string cacheKey( aStepPath.ToUTF8().data() );

    {
        std::lock_guard<std::mutex> lock( s_lantuStepCacheMutex );
        auto it = s_lantuStepVertexCache.find( cacheKey );
        if( it != s_lantuStepVertexCache.end()
            && it->second.fileSize == fsize
            && it->second.mtimeTick == mtimeTick )
        {
            aOutVertices = it->second.vertices;
            return !aOutVertices.empty();
        }
    }

    std::ifstream ifs( fsPath, std::ios::binary );
    if( !ifs )
        return false;

    std::string data( static_cast<size_t>( fsize ), '\0' );
    if( !ifs.read( data.data(), static_cast<std::streamsize>( fsize ) ) )
        return false;

    std::unordered_map<int, VECTOR3D> cartesianPts;
    std::vector<int>                  vertexRefs;
    cartesianPts.reserve( 1024 );
    vertexRefs.reserve( 1024 );

    const char*  buf = data.data();
    const size_t n   = data.size();
    size_t       i   = 0;

    while( i < n )
    {
        const size_t pos = data.find( '#', i );
        if( pos == std::string::npos )
            break;

        if( pos > 0 )
        {
            const char prev = buf[pos - 1];
            if( prev != '\n' && prev != '\r' && prev != ' ' && prev != '\t' && prev != ';' )
            {
                i = pos + 1;
                continue;
            }
        }

        size_t j = pos + 1;
        int    eid = 0;
        while( j < n && buf[j] >= '0' && buf[j] <= '9' )
        {
            eid = eid * 10 + ( buf[j] - '0' );
            ++j;
        }

        if( j == pos + 1 )
        {
            i = pos + 1;
            continue;
        }

        while( j < n && ( buf[j] == ' ' || buf[j] == '\t' || buf[j] == '\r' || buf[j] == '\n' ) )
            ++j;

        if( j >= n || buf[j] != '=' )
        {
            i = j;
            continue;
        }
        ++j;

        while( j < n && ( buf[j] == ' ' || buf[j] == '\t' || buf[j] == '\r' || buf[j] == '\n' ) )
            ++j;

        const size_t tStart = j;
        while( j < n && ( std::isalnum( static_cast<unsigned char>( buf[j] ) ) || buf[j] == '_' ) )
            ++j;

        const size_t tLen = j - tStart;

        size_t semi = j;
        bool   inSq = false;
        while( semi < n )
        {
            const char ch = buf[semi];
            if( ch == '\'' )
                inSq = !inSq;
            else if( !inSq && ch == ';' )
                break;
            ++semi;
        }

        if( semi >= n )
            break;

        if( tLen == 15 && std::memcmp( buf + tStart, "CARTESIAN_POINT", 15 ) == 0 )
        {
            size_t lp = std::string::npos;
            for( size_t k = semi; k > j; --k )
            {
                if( buf[k - 1] == '(' )
                {
                    lp = k - 1;
                    break;
                }
            }

            if( lp != std::string::npos )
            {
                const size_t rp = data.find( ')', lp + 1 );
                if( rp != std::string::npos && rp < semi )
                {
                    const size_t c1 = data.find( ',', lp + 1 );
                    const size_t c2 = ( c1 != std::string::npos && c1 < rp ) ? data.find( ',', c1 + 1 ) : std::string::npos;
                    if( c1 != std::string::npos && c2 != std::string::npos && c2 < rp )
                    {
                        double x = 0.0, y = 0.0, z = 0.0;
                        if( lantuParseDoubleAscii( buf + lp + 1, buf + c1, x )
                            && lantuParseDoubleAscii( buf + c1 + 1, buf + c2, y )
                            && lantuParseDoubleAscii( buf + c2 + 1, buf + rp, z ) )
                        {
                            cartesianPts[eid] = VECTOR3D( x, y, z );
                        }
                    }
                }
            }
        }
        else if( tLen == 12 && std::memcmp( buf + tStart, "VERTEX_POINT", 12 ) == 0 )
        {
            size_t k = j;
            while( k < semi )
            {
                const size_t hp = data.find( '#', k );
                if( hp == std::string::npos || hp >= semi )
                    break;

                size_t m   = hp + 1;
                int    ref = 0;
                while( m < semi && buf[m] >= '0' && buf[m] <= '9' )
                {
                    ref = ref * 10 + ( buf[m] - '0' );
                    ++m;
                }

                if( m > hp + 1 )
                    vertexRefs.push_back( ref );

                k = m;
            }
        }

        i = semi + 1;
    }

    aOutVertices.reserve( vertexRefs.size() );
    for( int ref : vertexRefs )
    {
        auto it = cartesianPts.find( ref );
        if( it != cartesianPts.end() )
            aOutVertices.push_back( it->second );
    }

    if( aOutVertices.size() < 3 )
    {
        aOutVertices.clear();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock( s_lantuStepCacheMutex );
        s_lantuStepVertexCache[cacheKey] = LANTU_STEP_VERTEX_CACHE{ fsize, mtimeTick, aOutVertices };
    }

    return true;
}


static wxString lantuResolveStepModelPath( const wxString& aModelFilename,
                                           const wxString& aLibUri,
                                           const wxString& aProjectDir,
                                           const wxString& aBoardDir )
{
    if( aModelFilename.IsEmpty() )
        return wxEmptyString;

    wxString raw = aModelFilename;
    if( !aProjectDir.IsEmpty() )
    {
        raw.Replace( wxS( "${KIPRJMOD}" ), aProjectDir );
        raw.Replace( wxS( "$(KIPRJMOD)" ), aProjectDir );
    }

    raw = wxExpandEnvVars( raw );
    raw.Replace( wxS( "\\" ), wxS( "/" ) );

    auto checkStepCandidate = []( const wxString& aPath ) -> wxString
    {
        if( aPath.IsEmpty() )
            return wxEmptyString;

        wxFileName fn( aPath );
        fn.Normalize( wxPATH_NORM_DOTS | wxPATH_NORM_ABSOLUTE );
        wxString ext = fn.GetExt().Lower();

        if( ( ext == wxS( "step" ) || ext == wxS( "stp" ) ) && fn.FileExists() )
            return fn.GetFullPath();

        if( ext == wxS( "wrl" ) )
        {
            wxFileName stepFn( fn );
            stepFn.SetExt( wxS( "step" ) );
            if( stepFn.FileExists() )
                return stepFn.GetFullPath();

            stepFn.SetExt( wxS( "stp" ) );
            if( stepFn.FileExists() )
                return stepFn.GetFullPath();
        }

        return wxEmptyString;
    };

    if( wxString direct = checkStepCandidate( raw ); !direct.IsEmpty() )
        return direct;

    wxFileName rawFn( raw );
    wxString   baseName = rawFn.GetFullName();

    std::vector<wxString> baseDirs;
    auto pushDir = [&]( const wxString& aDir )
    {
        if( !aDir.IsEmpty() )
            baseDirs.push_back( aDir );
    };

    if( !aLibUri.IsEmpty() )
    {
        pushDir( aLibUri );
        wxFileName libParent( aLibUri, wxEmptyString );
        libParent.RemoveLastDir();
        pushDir( libParent.GetPath() );
    }

    pushDir( aProjectDir );
    pushDir( aBoardDir );

    wxString tempDir = wxFileName::GetTempDir();
    if( !tempDir.IsEmpty() )
    {
        const wxString sep = wxFileName::GetPathSeparator();
        pushDir( tempDir + sep + wxS( "LantuBOM.pretty" ) );
        pushDir( tempDir + sep + wxS( "LantuBOM.pretty" ) + sep + wxS( "packages3d" ) );
        pushDir( tempDir + sep + wxS( "packages3d" ) );
        pushDir( tempDir );
    }

    const wxString sep = wxFileName::GetPathSeparator();

    for( const wxString& dir : baseDirs )
    {
        if( !rawFn.IsAbsolute() )
        {
            if( wxString hit = checkStepCandidate( dir + sep + raw ); !hit.IsEmpty() )
                return hit;
        }

        if( !baseName.IsEmpty() )
        {
            if( wxString hit = checkStepCandidate( dir + sep + wxS( "packages3d" ) + sep + baseName ); !hit.IsEmpty() )
                return hit;

            if( wxString hit = checkStepCandidate( dir + sep + baseName ); !hit.IsEmpty() )
                return hit;
        }
    }

    return wxEmptyString;
}


static bool lantuIsTargetLantuFootprint( const FOOTPRINT* aFp, const wxString& aLibUri )
{
    if( !aFp )
        return false;

    wxString nick = aFp->GetFPID().GetLibNickname();
    if( nick.CmpNoCase( wxS( "LantuBOM" ) ) == 0 )
        return true;

    if( !aLibUri.IsEmpty() && aLibUri.Lower().Contains( wxS( "lantubom" ) ) )
        return true;

    for( const FP_3DMODEL& m : aFp->Models() )
    {
        wxString low = m.m_Filename.Lower();
        if( low.Contains( wxS( "lantubom" ) )
            || low.StartsWith( wxS( "packages3d/" ) )
            || low.StartsWith( wxS( "packages3d\\" ) ) )
        {
            return true;
        }
    }

    return false;
}


static bool lantuAlignFootprint3DModels( FOOTPRINT* aFp,
                                         const wxString& aLibUri,
                                         const wxString& aProjectDir,
                                         const wxString& aBoardDir )
{
    if( !aFp || aFp->Models().empty() || !lantuIsTargetLantuFootprint( aFp, aLibUri ) )
        return false;

    // 1. 提取只读局部坐标下的焊盘与丝印/装配框包围盒（绝不修改原封装位置、旋转、焊盘）
    const FOOTPRINT*           inspectFp = aFp;
    std::unique_ptr<FOOTPRINT> localClone;
    const bool                 isFlipped = aFp->IsFlipped();
    const bool                 needsNorm = isFlipped
                                           || aFp->GetPosition() != VECTOR2I( 0, 0 )
                                           || aFp->GetOrientation() != ANGLE_0;

    if( needsNorm )
    {
        localClone.reset( static_cast<FOOTPRINT*>( aFp->Clone() ) );
        localClone->SetParent( nullptr );
        localClone->SetParentGroup( nullptr );
        localClone->SetPosition( VECTOR2I( 0, 0 ) );
        localClone->SetOrientation( ANGLE_0 );
        inspectFp = localClone.get();
    }

    const double iuPerMm = static_cast<double>( pcbIUScale.mmToIU( 1.0 ) );
    if( iuPerMm <= 0.0 )
        return false;

    double padX0 = std::numeric_limits<double>::max();
    double padX1 = std::numeric_limits<double>::lowest();
    double padY0 = std::numeric_limits<double>::max();
    double padY1 = std::numeric_limits<double>::lowest();
    bool   hasPads  = false;
    bool   isAllSmd = true;

    auto mergeLocalBox = [&]( const BOX2I& aBox, double& rX0, double& rX1, double& rY0, double& rY1, bool& rHas )
    {
        const double x0 = static_cast<double>( std::min( aBox.GetLeft(), aBox.GetRight() ) ) / iuPerMm;
        const double x1 = static_cast<double>( std::max( aBox.GetLeft(), aBox.GetRight() ) ) / iuPerMm;
        double       y0 = static_cast<double>( std::min( aBox.GetTop(), aBox.GetBottom() ) ) / iuPerMm;
        double       y1 = static_cast<double>( std::max( aBox.GetTop(), aBox.GetBottom() ) ) / iuPerMm;

        if( isFlipped )
        {
            const double ny0 = -y1;
            const double ny1 = -y0;
            y0 = ny0;
            y1 = ny1;
        }

        rX0  = std::min( rX0, x0 );
        rX1  = std::max( rX1, x1 );
        rY0  = std::min( rY0, y0 );
        rY1  = std::max( rY1, y1 );
        rHas = true;
    };

    for( const PAD* pad : inspectFp->Pads() )
    {
        if( !pad )
            continue;

        if( pad->HasHole() )
            isAllSmd = false;

        mergeLocalBox( pad->GetBoundingBox(), padX0, padX1, padY0, padY1, hasPads );
    }

    if( !hasPads )
        return false;

    const double padCx    = 0.5 * ( padX0 + padX1 );
    const double padCy    = 0.5 * ( padY0 + padY1 );
    const double padSpanX = padX1 - padX0;
    const double padSpanY = padY1 - padY0;

    double silkX0 = std::numeric_limits<double>::max();
    double silkX1 = std::numeric_limits<double>::lowest();
    double silkY0 = std::numeric_limits<double>::max();
    double silkY1 = std::numeric_limits<double>::lowest();
    bool   hasSilk = false;

    const PCB_LAYER_ID targetSilk = isFlipped ? B_SilkS : F_SilkS;
    const PCB_LAYER_ID targetFab  = isFlipped ? B_Fab : F_Fab;

    auto scanGraphics = [&]( const auto& aFpRef )
    {
        if constexpr( requires { aFpRef.GraphicalItems(); } )
        {
            for( const BOARD_ITEM* item : aFpRef.GraphicalItems() )
            {
                if( !item )
                    continue;

                const KICAD_T t = item->Type();
                if( t == PCB_TEXT_T || t == PCB_FIELD_T || t == PCB_TEXTBOX_T )
                    continue;

                const PCB_LAYER_ID layer = item->GetLayer();
                if( layer != targetSilk && layer != targetFab )
                    continue;

                mergeLocalBox( item->GetBoundingBox(), silkX0, silkX1, silkY0, silkY1, hasSilk );
            }
        }
    };
    scanGraphics( *inspectFp );

    const double fpX0   = hasSilk ? std::min( padX0, silkX0 ) : padX0;
    const double fpX1   = hasSilk ? std::max( padX1, silkX1 ) : padX1;
    const double fpY0   = hasSilk ? std::min( padY0, silkY0 ) : padY0;
    const double fpY1   = hasSilk ? std::max( padY1, silkY1 ) : padY1;
    const double fpCx3d = 0.5 * ( fpX0 + fpX1 );
    const double fpCy3d = -0.5 * ( fpY0 + fpY1 ); // KiCad 3D 坐标 Y_3d = -Y_pcb

    const double silkCx     = hasSilk ? 0.5 * ( silkX0 + silkX1 ) : padCx;
    const double silkCy     = hasSilk ? 0.5 * ( silkY0 + silkY1 ) : padCy;
    const double silkSpanX  = hasSilk ? ( silkX1 - silkX0 ) : padSpanX;
    const double silkSpanY  = hasSilk ? ( silkY1 - silkY0 ) : padSpanY;
    const double silkPadAsym = hasSilk ? std::hypot( silkCx - padCx, silkCy - padCy ) : 0.0;

    wxString fpNameUpper = aFp->GetFPID().GetLibItemName().wx_str();
    fpNameUpper.MakeUpper();

    constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
    bool             anyChanged = false;

    // 2. 逐个校准该封装的 3D 模型偏移（仅修改 m_Offset，不动任何其他属性）
    for( FP_3DMODEL& model : aFp->Models() )
    {
        wxString stepPath = lantuResolveStepModelPath( model.m_Filename, aLibUri, aProjectDir, aBoardDir );
        if( stepPath.IsEmpty() )
            continue;

        std::vector<VECTOR3D> rawVerts;
        if( !lantuLoadStepVertices( stepPath, rawVerts ) )
            continue;

        const double sx = ( model.m_Scale.x != 0.0 ) ? model.m_Scale.x : 1.0;
        const double sy = ( model.m_Scale.y != 0.0 ) ? model.m_Scale.y : 1.0;
        const double sz = ( model.m_Scale.z != 0.0 ) ? model.m_Scale.z : 1.0;

        // 按 KiCad 3D 渲染器约定（逆旋转 -rx, -ry, -rz，顺序 Rz * Ry * Rx）计算旋转后包围盒
        const double ax = -model.m_Rotation.x * kDegToRad;
        const double ay = -model.m_Rotation.y * kDegToRad;
        const double az = -model.m_Rotation.z * kDegToRad;

        const double cax = std::cos( ax ), sax = std::sin( ax );
        const double cay = std::cos( ay ), say = std::sin( ay );
        const double caz = std::cos( az ), saz = std::sin( az );

        double xMinR = std::numeric_limits<double>::max();
        double xMaxR = std::numeric_limits<double>::lowest();
        double yMinR = std::numeric_limits<double>::max();
        double yMaxR = std::numeric_limits<double>::lowest();
        double zMinR = std::numeric_limits<double>::max();
        double zMaxR = std::numeric_limits<double>::lowest();
        size_t aboveSeatingCount = 0;

        for( const VECTOR3D& v : rawVerts )
        {
            const double px = v.x * sx;
            const double py = v.y * sy;
            const double pz = v.z * sz;

            // Rx
            const double x1 = px;
            const double y1 = cax * py - sax * pz;
            const double z1 = sax * py + cax * pz;

            // Ry
            const double x2 = cay * x1 + say * z1;
            const double y2 = y1;
            const double z2 = -say * x1 + cay * z1;

            // Rz
            const double x3 = caz * x2 - saz * y2;
            const double y3 = saz * x2 + caz * y2;
            const double z3 = z2;

            xMinR = std::min( xMinR, x3 );
            xMaxR = std::max( xMaxR, x3 );
            yMinR = std::min( yMinR, y3 );
            yMaxR = std::max( yMaxR, y3 );
            zMinR = std::min( zMinR, z3 );
            zMaxR = std::max( zMaxR, z3 );

            if( z3 >= -0.05 )
                ++aboveSeatingCount;
        }

        const double cxRot      = 0.5 * ( xMinR + xMaxR );
        const double cyRot      = 0.5 * ( yMinR + yMaxR );
        const double modelSpanX = xMaxR - xMinR;
        const double modelSpanY = yMaxR - yMinR;
        const double aboveRatio = static_cast<double>( aboveSeatingCount ) / static_cast<double>( rawVerts.size() );

        double target2dX = padCx;
        double target2dY = padCy;
        if( hasSilk )
        {
            const double errPad  = std::abs( modelSpanX - padSpanX ) + std::abs( modelSpanY - padSpanY );
            const double errSilk = std::abs( modelSpanX - silkSpanX ) + std::abs( modelSpanY - silkSpanY );
            if( errSilk + 0.35 < errPad )
            {
                target2dX = silkCx;
                target2dY = silkCy;
            }
        }

        const double tx3d = target2dX;
        const double ty3d = -target2dY;

        auto modelCenterErrToFp = [&]( double aCandOx, double aCandOy ) -> double
        {
            return std::hypot( ( cxRot + aCandOx ) - fpCx3d, ( cyRot + aCandOy ) - fpCy3d );
        };

        const double oldOxMm = model.m_Offset.x;
        const double oldOyMm = model.m_Offset.y;
        const double oldOzMm = model.m_Offset.z;

        const bool isAsymmetricConn =
                ( !isAllSmd )
                || ( silkPadAsym > 0.60 )
                || fpNameUpper.Contains( wxS( "CONN" ) )
                || fpNameUpper.Contains( wxS( "USB" ) )
                || fpNameUpper.Contains( wxS( "FPC" ) )
                || fpNameUpper.Contains( wxS( "FFC" ) )
                || fpNameUpper.Contains( wxS( "JACK" ) )
                || fpNameUpper.Contains( wxS( "RJ45" ) )
                || fpNameUpper.Contains( wxS( "HDR" ) )
                || fpNameUpper.Contains( wxS( "HEADER" ) )
                || fpNameUpper.Contains( wxS( "SW-" ) )
                || fpNameUpper.Contains( wxS( "KEY-" ) )
                || fpNameUpper.Contains( wxS( "RELAY" ) );

        const bool xyEccentric = ( std::hypot( cxRot, cyRot ) > 0.15 );

        double newOxMm = oldOxMm;
        double newOyMm = oldOyMm;
        double newOzMm = oldOzMm;

        if( !isAllSmd )
        {
            // 插件器件：检测 JLC2KiCadLib (WRL归一化负向Z偏移) 与原生 STEP 负向引脚坐标叠加造成的双重穿板下沉
            const bool zDoubleShifted = ( zMinR < -0.25 && zMaxR > 0.25 && oldOzMm <= zMinR * 0.55 );

            if( zDoubleShifted )
            {
                const double diffZ = oldOzMm - zMinR;
                if( std::abs( diffZ ) <= 0.35 || ( diffZ > 0.0 && aboveRatio >= 0.65 ) )
                    newOzMm = 0.0;
                else
                    newOzMm = diffZ;

                if( xyEccentric )
                {
                    const double errKeep = modelCenterErrToFp( oldOxMm, oldOyMm );
                    const double errComp = modelCenterErrToFp( oldOxMm - cxRot, oldOyMm - cyRot );
                    if( errComp < errKeep )
                    {
                        newOxMm = oldOxMm - cxRot;
                        newOyMm = oldOyMm - cyRot;
                    }
                }
            }
            else
            {
                if( xyEccentric && ( std::abs( oldOxMm ) > 0.05 || std::abs( oldOyMm ) > 0.05 ) )
                {
                    const double errKeep = modelCenterErrToFp( oldOxMm, oldOyMm );
                    const double errComp = modelCenterErrToFp( oldOxMm - cxRot, oldOyMm - cyRot );
                    if( errComp + 0.35 < errKeep && errComp < 0.80 )
                    {
                        newOxMm = oldOxMm - cxRot;
                        newOyMm = oldOyMm - cyRot;
                    }
                }

                // 极端异常兜底（整体高空悬空 > 3mm 或完全埋入板底 < -3mm）
                if( ( zMinR + newOzMm ) > 3.0 && zMinR >= -0.05 )
                    newOzMm = -zMinR;
                else if( ( zMaxR + newOzMm ) < -3.0 )
                    newOzMm = -zMinR;
            }
        }
        else
        {
            // 纯贴片器件 (SMD)：底面精准贴合 PCB 顶面 (Z = 0)
            newOzMm = -zMinR;

            const bool hasNativeXy = ( std::abs( oldOxMm ) > 0.01 || std::abs( oldOyMm ) > 0.01 );
            if( isAsymmetricConn && hasNativeXy )
            {
                const double errKeep = modelCenterErrToFp( oldOxMm, oldOyMm );
                const double errComp = modelCenterErrToFp( oldOxMm - cxRot, oldOyMm - cyRot );
                if( xyEccentric && errComp + 0.35 < errKeep && errComp < 0.80 )
                {
                    newOxMm = oldOxMm - cxRot;
                    newOyMm = oldOyMm - cyRot;
                }
            }
            else
            {
                newOxMm = tx3d - cxRot;
                newOyMm = ty3d - cyRot;
            }
        }

        if( std::abs( newOxMm - oldOxMm ) > 0.01
            || std::abs( newOyMm - oldOyMm ) > 0.01
            || std::abs( newOzMm - oldOzMm ) > 0.01 )
        {
            model.m_Offset.x = newOxMm;
            model.m_Offset.y = newOyMm;
            model.m_Offset.z = newOzMm;
            anyChanged       = true;
        }
    }

    return anyChanged;
}

} // namespace



LEAK_AT_EXIT<std::map<wxString, LIB_DATA>> FOOTPRINT_LIBRARY_ADAPTER::GlobalLibraries;

LEAK_AT_EXIT<std::shared_mutex> FOOTPRINT_LIBRARY_ADAPTER::GlobalLibraryMutex;

LEAK_AT_EXIT<std::map<wxString, std::vector<std::unique_ptr<FOOTPRINT>>>> FOOTPRINT_LIBRARY_ADAPTER::PreloadedFootprints;

std::shared_mutex FOOTPRINT_LIBRARY_ADAPTER::PreloadedFootprintsMutex;

LEAK_AT_EXIT<std::map<wxString, long long>> FOOTPRINT_LIBRARY_ADAPTER::PreloadedTimestamps;


FOOTPRINT_LIBRARY_ADAPTER::FOOTPRINT_LIBRARY_ADAPTER( LIBRARY_MANAGER& aManager ) :
        LIBRARY_MANAGER_ADAPTER( aManager )
{
}


FOOTPRINT_LIBRARY_ADAPTER::~FOOTPRINT_LIBRARY_ADAPTER()
{
    evictOwnedGlobalEntries();
}


wxString FOOTPRINT_LIBRARY_ADAPTER::GlobalPathEnvVariableName()
{
    return ENV_VAR::GetVersionedEnvVarName( wxS( "FOOTPRINT_DIR" ) );
}


void FOOTPRINT_LIBRARY_ADAPTER::enumerateLibrary( LIB_DATA* aLib, const wxString& aUri )
{
    wxArrayString namesAS;
    std::map<std::string, UTF8> options = aLib->row->GetOptionsMap();
    PCB_IO* plugin = pcbplugin( aLib );
    wxString nickname = aLib->row->Nickname();

    long long timestamp = plugin->GetLibraryTimestamp( aUri );

    // Hold across the enumerate-then-borrow sequence: GetEnumeratedFootprint returns borrowed
    // FP_CACHE pointers, so no other thread may rebuild the cache until we finish cloning.
    std::lock_guard pluginGuard( pluginMutex( nickname ) );

    // FootprintEnumerate populates the plugin's internal FP_CACHE with parsed footprints
    plugin->FootprintEnumerate( namesAS, aUri, false, &options );

    std::vector<std::unique_ptr<FOOTPRINT>> footprints;
    footprints.reserve( namesAS.size() );

    // For plugins with internal caches (like kicad_sexpr), GetEnumeratedFootprint returns
    // a borrowed pointer and ClearCachedFootprints handles cleanup. For other plugins,
    // GetEnumeratedFootprint allocates new memory that we must delete after cloning.
    const bool pluginCaches = plugin->CachesEnumeratedFootprints();

    for( const wxString& footprintName : namesAS )
    {
        try
        {
            const FOOTPRINT* cached = plugin->GetEnumeratedFootprint( aUri, footprintName, &options );

            if( !cached )
                continue;

            // Preserve disk UUIDs in the cache that serves keep-UUID loads
            FOOTPRINT* footprint = static_cast<FOOTPRINT*>( cached->Clone() );
            footprint->SetParent( nullptr );
            footprint->SetParentGroup( nullptr );

            // For non-caching plugins, delete the allocated footprint now that we've cloned it
            if( !pluginCaches )
                delete cached;

            LIB_ID id = footprint->GetFPID();
            id.SetLibNickname( nickname );
            footprint->SetFPID( id );
            lantuAlignFootprint3DModels( footprint, aUri, wxEmptyString, wxEmptyString );
            footprints.emplace_back( footprint );
        }
        catch( IO_ERROR& e )
        {
            wxLogTrace( traceLibraries, "FP: %s:%s enumeration error: %s",
                        nickname, footprintName, e.What() );
        }
    }

    {
        std::unique_lock lock( PreloadedFootprintsMutex );
        PreloadedFootprints.Get()[nickname] = std::move( footprints );
        PreloadedTimestamps.Get()[nickname] = timestamp;
    }

    // Clear the plugin's FP_CACHE now that we've copied footprints to PreloadedFootprints.
    // This eliminates the double-caching that was consuming ~1.2GB of extra RAM.
    plugin->ClearCachedFootprints( aUri );
}


std::optional<LIB_STATUS> FOOTPRINT_LIBRARY_ADAPTER::LoadOne( LIB_DATA* aLib )
{
    aLib->status.load_status = LOAD_STATUS::LOADING;

    std::map<std::string, UTF8> options = aLib->row->GetOptionsMap();

    try
    {
        std::lock_guard pluginGuard( pluginMutex( aLib->row->Nickname() ) );

        wxArrayString dummyList;
        pcbplugin( aLib )->FootprintEnumerate( dummyList, getUri( aLib->row ), false, &options );
        aLib->status.load_status = LOAD_STATUS::LOADED;
    }
    catch( IO_ERROR& e )
    {
        aLib->status.load_status = LOAD_STATUS::LOAD_ERROR;
        aLib->status.error = LIBRARY_ERROR( e.Problem(), e.Where() );
        wxLogTrace( traceLibraries, "FP: %s: plugin threw exception: %s", aLib->row->Nickname(), e.What() );
    }

    return aLib->status;
}


std::optional<LIB_STATUS> FOOTPRINT_LIBRARY_ADAPTER::LoadOne( const wxString& nickname )
{
    LIBRARY_RESULT<LIB_DATA*> result = loadIfNeeded( nickname );

    if( result.has_value() )
        return LoadOne( *result );

    return LIB_STATUS{
        .load_status = LOAD_STATUS::LOAD_ERROR,
        .error = LIBRARY_ERROR( { result.error() } )
    };
}


std::vector<FOOTPRINT*> FOOTPRINT_LIBRARY_ADAPTER::GetFootprints( const wxString& aNickname, bool aBestEfforts )
{
    std::vector<FOOTPRINT*> footprints;

    std::shared_lock lock( PreloadedFootprintsMutex );
    auto it = PreloadedFootprints.Get().find( aNickname );

    if( it == PreloadedFootprints.Get().end() )
        return footprints;

    footprints.reserve( it->second.size() );

    for( const auto& fp : it->second )
        footprints.push_back( fp.get() );

    return footprints;
}



std::vector<wxString> FOOTPRINT_LIBRARY_ADAPTER::GetFootprintNames( const wxString& aNickname, bool aBestEfforts )
{
    // TODO(JE) can we kill wxArrayString in internal API?
    wxArrayString namesAS;
    std::vector<wxString> names;

    if( std::optional<const LIB_DATA*> maybeLib = fetchIfLoaded( aNickname ) )
    {
        const LIB_DATA* lib = *maybeLib;
        std::map<std::string, UTF8> options = lib->row->GetOptionsMap();

        try
        {
            std::lock_guard pluginGuard( pluginMutex( aNickname ) );

            pcbplugin( lib )->FootprintEnumerate( namesAS, getUri( lib->row ), true, &options );
        }
        catch( IO_ERROR& e )
        {
            wxLogTrace( traceLibraries, "FP: Exception enumerating library %s: %s", lib->row->Nickname(), e.What() );
        }
    }

    for( const wxString& name : namesAS )
        names.emplace_back( name );

    return names;
}


long long FOOTPRINT_LIBRARY_ADAPTER::GenerateTimestamp( const wxString* aNickname )
{
    long long hash = 0;

    if( aNickname )
    {
        wxCHECK( HasLibrary( *aNickname, true ), hash );

        if( std::optional<const LIB_DATA*> r = fetchIfLoaded( *aNickname ); r.has_value() )
        {
            PCB_IO* plugin = dynamic_cast<PCB_IO*>( ( *r )->plugin.get() );
            wxCHECK( plugin, hash );
            return plugin->GetLibraryTimestamp( LIBRARY_MANAGER::GetFullURI( ( *r )->row, true ) )
                    + wxHashTable::MakeKey( *aNickname );
        }
    }

    for( const wxString& nickname : GetLibraryNames() )
    {
        if( std::optional<const LIB_DATA*> r = fetchIfLoaded( nickname ); r.has_value() )
        {
            wxCHECK2( ( *r )->plugin->IsPCB_IO(), continue );
            PCB_IO* plugin = static_cast<PCB_IO*>( ( *r )->plugin.get() );
            hash += plugin->GetLibraryTimestamp( LIBRARY_MANAGER::GetFullURI( ( *r )->row, true ) )
                        + wxHashTable::MakeKey( nickname );
        }
    }

    return hash;
}


void FOOTPRINT_LIBRARY_ADAPTER::RefreshLibraryIfChanged( const wxString& aNickname )
{
    std::optional<LIB_DATA*> maybeLib = fetchIfLoaded( aNickname );

    if( !maybeLib )
        return;

    LIB_DATA* lib = *maybeLib;
    PCB_IO*   plugin = dynamic_cast<PCB_IO*>( lib->plugin.get() );

    if( !plugin )
        return;

    wxString  uri = getUri( lib->row );
    long long currentTimestamp = plugin->GetLibraryTimestamp( uri );

    {
        std::shared_lock lock( PreloadedFootprintsMutex );
        auto             tsIt = PreloadedTimestamps.Get().find( aNickname );

        if( tsIt != PreloadedTimestamps.Get().end() && tsIt->second == currentTimestamp )
            return;

        wxLogTrace( traceLibraries, "FP: %s changed on disk, re-enumerating", aNickname );
    }

    enumerateLibrary( lib, uri );
}


void FOOTPRINT_LIBRARY_ADAPTER::RefreshChangedLibraries()
{
    for( const wxString& nickname : GetLibraryNames() )
    {
        // An unreadable library must not stop the others, nor escape into the caller.
        try
        {
            RefreshLibraryIfChanged( nickname );
        }
        catch( const IO_ERROR& e )
        {
            wxLogTrace( traceLibraries, "FP: %s: refresh failed: %s", nickname, e.What() );
        }
    }
}


bool FOOTPRINT_LIBRARY_ADAPTER::FootprintExists( const wxString& aNickname, const wxString& aName )
{
    if( std::optional<const LIB_DATA*> maybeLib = fetchIfLoaded( aNickname ) )
    {
        const LIB_DATA* lib = *maybeLib;
        std::map<std::string, UTF8> options = lib->row->GetOptionsMap();

        std::lock_guard pluginGuard( pluginMutex( aNickname ) );

        return pcbplugin( lib )->FootprintExists( getUri( lib->row ), aName, &options );
    }

    return false;
}


FOOTPRINT* FOOTPRINT_LIBRARY_ADAPTER::LoadFootprint( const wxString& aNickname, const wxString& aName, bool aKeepUUID )
{
    // First check if the footprint is in PreloadedFootprints and clone from there.
    // This avoids re-parsing the file and keeps FP_CACHE from being repopulated.
    {
        std::shared_lock lock( PreloadedFootprintsMutex );
        auto libIt = PreloadedFootprints.Get().find( aNickname );

        if( libIt != PreloadedFootprints.Get().end() )
        {
            for( const auto& fp : libIt->second )
            {
                if( fp->GetFPID().GetLibItemName() == UTF8( aName ) )
                {
                    FOOTPRINT* copy;

                    if( aKeepUUID )
                        copy = static_cast<FOOTPRINT*>( fp->Clone() );
                    else
                        copy = static_cast<FOOTPRINT*>( fp->Duplicate( IGNORE_PARENT_GROUP ) );

                    copy->SetParent( nullptr );
                    return copy;
                }
            }
        }
    }

    // Footprint not found in PreloadedFootprints, fall back to plugin.
    // This re-parses the file but is needed for footprints not yet enumerated.
    if( std::optional<const LIB_DATA*> lib = fetchIfLoaded( aNickname ) )
    {
        try
        {
            std::lock_guard pluginGuard( pluginMutex( aNickname ) );

            if( std::unique_ptr<FOOTPRINT> footprint =
                        pcbplugin( *lib )->FootprintLoad( getUri( ( *lib )->row ), aName, aKeepUUID ) )
            {
                LIB_ID id = footprint->GetFPID();
                id.SetLibNickname( ( *lib )->row->Nickname() );
                footprint->SetFPID( id );
                lantuAlignFootprint3DModels( footprint.get(), getUri( ( *lib )->row ), wxEmptyString, wxEmptyString );
                return footprint.release();
            }
        }
        catch( const IO_ERROR& ioe )
        {
            wxLogTrace( traceLibraries, "LoadFootprint: error loading %s:%s: %s", aNickname, aName, ioe.What() );
        }
    }
    else
    {
        wxLogTrace( traceLibraries, "LoadFootprint: requested library %s not loaded", aNickname );
    }

    return nullptr;
}


FOOTPRINT* FOOTPRINT_LIBRARY_ADAPTER::LoadFootprintWithOptionalNickname( const LIB_ID& aFootprintId, bool aKeepUUID )
{
    wxString nickname = aFootprintId.GetLibNickname();
    wxString footprintName = aFootprintId.GetLibItemName();

    if( nickname.size() )
        return LoadFootprint( nickname, footprintName, aKeepUUID );

    // nickname is empty, sequentially search (alphabetically) all libs/nicks for first match:
    for( const wxString& library : GetLibraryNames() )
    {
        // FootprintLoad() returns NULL on not found, does not throw exception
        // unless there's an IO_ERROR.
        if( FOOTPRINT* ret = LoadFootprint( library, footprintName, aKeepUUID ) )
            return ret;
    }

    return nullptr;
}


FOOTPRINT_LIBRARY_ADAPTER::SAVE_T FOOTPRINT_LIBRARY_ADAPTER::SaveFootprint( const wxString& aNickname,
                                                                            const FOOTPRINT* aFootprint,
                                                                            bool aOverwrite )
{
    wxCHECK( aFootprint, SAVE_SKIPPED );

    if( std::optional<const LIB_DATA*> lib = fetchIfLoaded( aNickname ) )
    {
        // Serialize the load-check / save / cache-update sequence against a concurrent rebuild.
        std::lock_guard pluginGuard( pluginMutex( aNickname ) );

        if( !aOverwrite )
        {
            wxString fpname = aFootprint->GetFPID().GetLibItemName();

            try
            {
                std::unique_ptr<FOOTPRINT> existing =
                        pcbplugin( *lib )->FootprintLoad( getUri( ( *lib )->row ), fpname, false );

                if( existing )
                    return SAVE_SKIPPED;
            }
            catch( IO_ERROR& e )
            {
                wxLogTrace( traceLibraries, "SaveFootprint: error checking for existing footprint %s: %s",
                            aFootprint->GetFPIDAsString(), e.What() );
                return SAVE_SKIPPED;
            }
        }

        try
        {
            pcbplugin( *lib )->FootprintSave( getUri( ( *lib )->row ), aFootprint );
        }
        catch( IO_ERROR& e )
        {
            // Re-throw rather than returning SAVE_SKIPPED; swallowing a write failure (read-only
            // file, full disk) would report a successful save while the file is unchanged.
            wxLogTrace( traceLibraries, "SaveFootprint: error saving %s: %s",
                        aFootprint->GetFPIDAsString(), e.What() );
            throw;
        }

        {
            std::unique_lock lock( PreloadedFootprintsMutex );
            auto             it = PreloadedFootprints.Get().find( aNickname );

            if( it != PreloadedFootprints.Get().end() )
            {
                wxString fpName = aFootprint->GetFPID().GetLibItemName();

                if( aOverwrite )
                {
                    auto& footprints = it->second;
                    footprints.erase( std::remove_if( footprints.begin(), footprints.end(),
                                                      [&fpName]( const std::unique_ptr<FOOTPRINT>& fp )
                                                      {
                                                          return fp->GetFPID().GetLibItemName().wx_str() == fpName;
                                                      } ),
                                      footprints.end() );
                }

                // Must match what FootprintSave() just wrote, UUIDs included
                FOOTPRINT* clone = static_cast<FOOTPRINT*>( aFootprint->Clone() );
                clone->SetParent( nullptr );
                clone->SetParentGroup( nullptr );

                LIB_ID id = clone->GetFPID();
                id.SetLibNickname( aNickname );
                clone->SetFPID( id );

                it->second.emplace_back( clone );
            }
        }

        return SAVE_OK;
    }
    else
    {
        wxLogTrace( traceLibraries, "SaveFootprint: requested library %s not loaded", aNickname );
        return SAVE_SKIPPED;
    }
}


void FOOTPRINT_LIBRARY_ADAPTER::DeleteFootprint( const wxString& aNickname, const wxString& aFootprintName )
{
    if( std::optional<const LIB_DATA*> lib = fetchIfLoaded( aNickname ) )
    {
        std::lock_guard pluginGuard( pluginMutex( aNickname ) );

        try
        {
            pcbplugin( *lib )->FootprintDelete( getUri( ( *lib )->row ), aFootprintName );
        }
        catch( IO_ERROR& e )
        {
            wxLogTrace( traceLibraries, "DeleteFootprint: error deleting %s:%s: %s", aNickname,
                        aFootprintName, e.What() );
            return;
        }

        {
            std::unique_lock lock( PreloadedFootprintsMutex );
            auto             it = PreloadedFootprints.Get().find( aNickname );

            if( it != PreloadedFootprints.Get().end() )
            {
                auto& footprints = it->second;
                footprints.erase( std::remove_if( footprints.begin(), footprints.end(),
                                                  [&aFootprintName]( const std::unique_ptr<FOOTPRINT>& fp )
                                                  {
                                                      return fp->GetFPID().GetLibItemName().wx_str() == aFootprintName;
                                                  } ),
                                  footprints.end() );
            }
        }
    }
    else
    {
        wxLogTrace( traceLibraries, "DeleteFootprint: requested library %s not loaded", aNickname );
    }
}


bool FOOTPRINT_LIBRARY_ADAPTER::IsFootprintLibWritable( const wxString& aLib )
{
    // Route through fetchIfLoaded() so LOAD_ERROR sentinel entries, which carry a null
    // plugin, are filtered out instead of dereferenced.
    if( std::optional<const LIB_DATA*> lib = fetchIfLoaded( aLib ) )
    {
        std::lock_guard pluginGuard( pluginMutex( aLib ) );

        return ( *lib )->plugin->IsLibraryWritable( getUri( ( *lib )->row ) );
    }

    return false;
}


LIBRARY_RESULT<IO_BASE*> FOOTPRINT_LIBRARY_ADAPTER::createPlugin( const LIBRARY_TABLE_ROW* row )
{
    PCB_IO_MGR::PCB_FILE_T type = PCB_IO_MGR::EnumFromStr( row->Type() );

    if( type == PCB_IO_MGR::NESTED_TABLE )
    {
        wxString   msg;
        wxFileName fileName( m_manager.GetFullURI( row, true ) );

        if( fileName.FileExists() )
            return tl::unexpected( LIBRARY_TABLE_OK() );
        else
            msg = wxString::Format( _( "Nested table '%s' not found." ), row->URI() );

        return tl::unexpected( LIBRARY_ERROR( msg ) );
    }
    else if( type == PCB_IO_MGR::PCB_FILE_UNKNOWN )
    {
        wxLogTrace( traceLibraries, "FP: Plugin type %s is unknown!", row->Type() );
        wxString msg = wxString::Format( _( "Unknown library type %s " ), row->Type() );
        return tl::unexpected( LIBRARY_ERROR( msg ) );
    }

    PCB_IO* plugin = PCB_IO_MGR::FindPlugin( type );
    wxCHECK( plugin, tl::unexpected( LIBRARY_ERROR( _( "Internal error" ) ) ) );

    wxLogTrace( traceLibraries, "FP: Library %s (%s) plugin created", row->Nickname(),
                magic_enum::enum_name( row->Scope() ) );

    return plugin;
}


PCB_IO* FOOTPRINT_LIBRARY_ADAPTER::pcbplugin( const LIB_DATA* aRow )
{
    // Note: can't use dynamic_cast across compile units on Mac
    wxCHECK( aRow->plugin->IsPCB_IO(), nullptr );
    PCB_IO* ret = static_cast<PCB_IO*>( aRow->plugin.get() );
    return ret;
}
