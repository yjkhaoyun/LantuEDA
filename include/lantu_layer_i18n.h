#pragma once

#include <unordered_map>
#include <wx/string.h>

/**
 * LantuEDA 图层中文显示映射（供 2D PCB 编辑器与 3D 查看器共用，对标嘉立创 EDA 专业版）
 * 仅用于 UI 显示，不改动底层存盘与 DSN 英文标准层名。
 */
inline wxString LantuTranslateLayerName( const wxString& aRawName )
{
    if( aRawName.IsEmpty() )
        return aRawName;

    // 保留尾部括号后缀（例如顶部下拉框自带的 "F.Cu (1)" -> "顶层 (1)"）
    wxString baseName = aRawName;
    wxString suffix;
    int      parenPos = aRawName.Find( wxS( " (" ) );
    if( parenPos != wxNOT_FOUND )
    {
        baseName = aRawName.Left( static_cast<size_t>( parenPos ) );
        suffix   = aRawName.Mid( static_cast<size_t>( parenPos ) );
    }

    static const std::unordered_map<wxString, wxString> kLayerMap = {
        { wxS( "F.Cu" ),          wxString::FromUTF8( "顶层" ) },
        { wxS( "B.Cu" ),          wxString::FromUTF8( "底层" ) },
        { wxS( "F.Silkscreen" ),  wxString::FromUTF8( "顶层丝印层" ) },
        { wxS( "B.Silkscreen" ),  wxString::FromUTF8( "底层丝印层" ) },
        { wxS( "F.SilkS" ),       wxString::FromUTF8( "顶层丝印层" ) },
        { wxS( "B.SilkS" ),       wxString::FromUTF8( "底层丝印层" ) },
        { wxS( "F.Mask" ),        wxString::FromUTF8( "顶层阻焊层" ) },
        { wxS( "B.Mask" ),        wxString::FromUTF8( "底层阻焊层" ) },
        { wxS( "F.Paste" ),       wxString::FromUTF8( "顶层锡膏层" ) },
        { wxS( "B.Paste" ),       wxString::FromUTF8( "底层锡膏层" ) },
        { wxS( "Solder Paste" ),  wxString::FromUTF8( "锡膏层" ) },
        { wxS( "Adhesive" ),      wxString::FromUTF8( "红胶层" ) },
        { wxS( "Edge.Cuts" ),     wxString::FromUTF8( "边框层 (板框)" ) },
        { wxS( "Margin" ),        wxString::FromUTF8( "板边禁布区" ) },
        { wxS( "F.Courtyard" ),   wxString::FromUTF8( "顶层占位层" ) },
        { wxS( "B.Courtyard" ),   wxString::FromUTF8( "底层占位层" ) },
        { wxS( "F.CrtYd" ),       wxString::FromUTF8( "顶层占位层" ) },
        { wxS( "B.CrtYd" ),       wxString::FromUTF8( "底层占位层" ) },
        { wxS( "F.Fab" ),         wxString::FromUTF8( "顶层装配层" ) },
        { wxS( "B.Fab" ),         wxString::FromUTF8( "底层装配层" ) },
        { wxS( "F.Adhesive" ),    wxString::FromUTF8( "顶层红胶层" ) },
        { wxS( "B.Adhesive" ),    wxString::FromUTF8( "底层红胶层" ) },
        { wxS( "F.Adhes" ),       wxString::FromUTF8( "顶层红胶层" ) },
        { wxS( "B.Adhes" ),       wxString::FromUTF8( "底层红胶层" ) },
        { wxS( "User.Drawings" ), wxString::FromUTF8( "文档层" ) },
        { wxS( "Dwgs.User" ),     wxString::FromUTF8( "文档层" ) },
        { wxS( "User.Comments" ), wxString::FromUTF8( "注释层" ) },
        { wxS( "Cmts.User" ),     wxString::FromUTF8( "注释层" ) },
        { wxS( "User.Eco1" ),     wxString::FromUTF8( "机械层1" ) },
        { wxS( "Eco1.User" ),     wxString::FromUTF8( "机械层1" ) },
        { wxS( "User.Eco2" ),     wxString::FromUTF8( "机械层2" ) },
        { wxS( "Eco2.User" ),     wxString::FromUTF8( "机械层2" ) },
        { wxS( "Rescue" ),        wxString::FromUTF8( "恢复层" ) },
    };

    auto it = kLayerMap.find( baseName );
    if( it != kLayerMap.end() )
        return it->second + suffix;

    // 内层铜皮：In1.Cu ~ In30.Cu -> 内层1 ~ 内层30
    if( baseName.StartsWith( wxS( "In" ) ) && baseName.EndsWith( wxS( ".Cu" ) ) )
    {
        wxString numPart = baseName.Mid( 2, baseName.Length() - 5 );
        long     num     = 0;
        if( numPart.ToLong( &num ) )
            return wxString::FromUTF8( "内层" ) + numPart + suffix;
    }

    // 自定义层：User.1 ~ User.45 -> 自定义层1 ~ 自定义层45
    if( baseName.StartsWith( wxS( "User." ) ) )
    {
        wxString numPart = baseName.Mid( 5 );
        long     num     = 0;
        if( numPart.ToLong( &num ) )
            return wxString::FromUTF8( "自定义层" ) + numPart + suffix;
    }

    return aRawName;
}