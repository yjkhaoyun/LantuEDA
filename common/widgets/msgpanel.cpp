/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2004 Jean-Pierre Charras, jaen-pierre.charras@gipsa-lab.inpg.com
 * Copyright (C) 2011 Wayne Stambaugh <stambaughw@verizon.net>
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

#include <widgets/msgpanel.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <wx/button.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcbuffer.h>
#include <wx/dcclient.h>
#include <wx/dcscreen.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/panel.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#if wxUSE_WEBVIEW
#include <wx/webview.h>
#endif

#include <advanced_config.h>
#include <eda_base_frame.h>
#include <kiid.h>
#include <widgets/ui_common.h>


namespace
{

constexpr int ACTION_BTN_NONE      = 0;
constexpr int ACTION_BTN_DETAIL    = 1;
constexpr int ACTION_BTN_DATASHEET = 2;

// Cross-module event ID for forwarding "place_symbol" from DIALOG_LANTU_PART_DETAIL (common)
// to SCH_DRAWING_TOOLS (eeschema) without modifying msgpanel.h or adding DLL symbol exports.
constexpr int kLantuDetailPlaceEventId = 29873;


static EDA_BASE_FRAME* findOwnerEdaFrame( wxWindow* aWindow )
{
    wxWindow* cur = aWindow;

    while( cur )
    {
        if( auto* edaFrame = dynamic_cast<EDA_BASE_FRAME*>( cur ) )
            return edaFrame;

        cur = cur->GetParent();
    }

    return nullptr;
}

struct MSG_ITEM_GEOM
{
    int      x = 0;
    int      width = 0;
    int      upperY = 0;
    int      lowerY = 0;
    wxString upperText;
    wxString lowerText;
};

struct MSG_PANEL_UX_STATE
{
    explicit MSG_PANEL_UX_STATE( EDA_MSG_PANEL* aOwner ) :
            toastTimer( aOwner )
    {
    }

    std::vector<MSG_ITEM_GEOM> geoms;
    int                        totalWidth = 0;
    int                        scrollX = 0;
    int                        hoverIndex = -1;
    int                        selectedIndex = -1;
    int                        hoverNavBtn = 0; // -1 = left arrow, 1 = right arrow, 0 = none
    int                        hoverActionBtn = ACTION_BTN_NONE;
    int                        pressedActionBtn = ACTION_BTN_NONE;
    bool                       isDragging = false;
    int                        dragStartX = 0;
    int                        dragStartScrollX = 0;
    wxString                   toastText;
    wxTimer                    toastTimer;

    // LantuEDA quick action metadata extracted from MsgPanel items
    wxString                   partCode;      // e.g. C52953270
    wxString                   partQuery;     // primary search keyword (prefer LCSC code, fallback model/value)
    wxString                   partModel;     // e.g. MX3.0-2x3PWZ
    wxString                   partFootprint; // e.g. CONN-TH_6P-P3.00_43045-0600 or Through Hole,Right Angle,P=3mm
    wxString                   datasheetUrl;  // explicit URL or LantuBOM OSS PDF URL
};

static std::unordered_map<const EDA_MSG_PANEL*, std::unique_ptr<MSG_PANEL_UX_STATE>> s_uxStates;


static MSG_PANEL_UX_STATE& getUxState( EDA_MSG_PANEL* aPanel )
{
    auto it = s_uxStates.find( aPanel );

    if( it == s_uxStates.end() )
        it = s_uxStates.emplace( aPanel, std::make_unique<MSG_PANEL_UX_STATE>( aPanel ) ).first;

    return *it->second;
}


static void copyStringToClipboard( const wxString& aText )
{
    if( aText.IsEmpty() )
        return;

    if( wxTheClipboard && wxTheClipboard->Open() )
    {
        wxTheClipboard->SetData( new wxTextDataObject( aText ) );
        wxTheClipboard->Close();
    }
}


static wxString truncateForMenuLabel( const wxString& aStr, size_t aMaxChars = 38 )
{
    wxString clean = aStr;
    clean.Replace( wxS( "\r" ), wxS( " " ) );
    clean.Replace( wxS( "\n" ), wxS( " " ) );

    if( clean.Length() > aMaxChars )
        return clean.Left( aMaxChars ) + wxS( "..." );

    return clean;
}


static wxString urlEncodeUtf8( const wxString& aText )
{
    std::string utf8( aText.utf8_str().data() );
    std::string encoded;
    encoded.reserve( utf8.size() * 3 );

    for( unsigned char ch : utf8 )
    {
        if( std::isalnum( ch ) || ch == '-' || ch == '_' || ch == '.' || ch == '~' )
        {
            encoded.push_back( static_cast<char>( ch ) );
        }
        else
        {
            char buf[4];
            std::snprintf( buf, sizeof( buf ), "%%%02X", static_cast<unsigned int>( ch ) );
            encoded.append( buf );
        }
    }

    return wxString::FromUTF8( encoded.c_str() );
}


static wxString escapeJsStringLiteral( const wxString& aText )
{
    wxString out;
    out.reserve( aText.Length() + 16 );

    for( size_t i = 0; i < aText.Length(); ++i )
    {
        wxUniChar ch = aText[i];

        if( ch == '\\' )
            out += wxS( "\\\\" );
        else if( ch == '\'' )
            out += wxS( "\\'" );
        else if( ch == '"' )
            out += wxS( "\\\"" );
        else if( ch == '\r' )
            out += wxS( "\\r" );
        else if( ch == '\n' )
            out += wxS( "\\n" );
        else
            out += ch;
    }

    return out;
}


static wxString buildLantuSearchUrl( const wxString& aQuery )
{
    wxString encoded = urlEncodeUtf8( aQuery.Strip( wxString::both ) );
    return wxS( "https://lantubom.com/search?action=select_symbol&mode=detail&keyword=" )
           + encoded + wxS( "&q=" ) + encoded;
}


static wxString extractStrictLcscCode( const wxString& aRaw )
{
    wxString s = aRaw.Strip( wxString::both );

    if( s.Length() < 5 || s.Length() > 11 )
        return wxEmptyString;

    wxUniChar first = s[0];
    if( first != 'C' && first != 'c' )
        return wxEmptyString;

    for( size_t i = 1; i < s.Length(); ++i )
    {
        if( s[i] < '0' || s[i] > '9' )
            return wxEmptyString;
    }

    return s.Upper();
}


static wxString extractLcscCodeFromComposite( const wxString& aText )
{
    wxString direct = extractStrictLcscCode( aText );
    if( !direct.IsEmpty() )
        return direct;

    // Match LantuBOM:C52953270 or LantuBOM:C52953270_CONN-TH_...
    wxString upper = aText.Upper();
    int      pos   = upper.Find( wxS( "LANTUBOM:C" ) );

    if( pos != wxNOT_FOUND )
    {
        size_t start = static_cast<size_t>( pos ) + 9; // points at 'C'
        size_t end   = start + 1;

        while( end < upper.Length() && upper[end] >= '0' && upper[end] <= '9' )
            ++end;

        wxString cand = upper.Mid( start, end - start );
        if( !extractStrictLcscCode( cand ).IsEmpty() )
            return cand;
    }

    return wxEmptyString;
}


static wxString cleanFootprintForSearch( const wxString& aRaw )
{
    wxString fp = aRaw.Strip( wxString::both );

    if( fp.IsEmpty() || fp == wxS( "~" ) )
        return wxEmptyString;

    int colonPos = fp.Find( ':' );
    if( colonPos != wxNOT_FOUND )
        fp = fp.Mid( static_cast<size_t>( colonPos ) + 1 ).Strip( wxString::both );

    // Strip leading C52953270_ prefix from LantuBOM footprint names like C52953270_CONN-TH_6P-P3.00_43045-0600
    int underPos = fp.Find( '_' );
    if( underPos != wxNOT_FOUND )
    {
        wxString prefix = fp.Left( static_cast<size_t>( underPos ) );
        if( !extractStrictLcscCode( prefix ).IsEmpty() )
            fp = fp.Mid( static_cast<size_t>( underPos ) + 1 ).Strip( wxString::both );
    }

    return fp;
}


static void parseMsgItemContent( const wxString& aUpper, const wxString& aLower,
                                 wxString& outPrimaryTitle, wxString& outPrimaryValue,
                                 wxString& outSecondaryTitle, wxString& outSecondaryValue )
{
    outPrimaryTitle.Clear();
    outPrimaryValue.Clear();
    outSecondaryTitle.Clear();
    outSecondaryValue.Clear();

    const wxString cnColon( L"\uFF1A" );
    bool upperHasColon = aUpper.Contains( wxS( ": " ) ) || aUpper.Contains( cnColon );
    bool lowerHasColon = aLower.Contains( wxS( ": " ) ) || aLower.Contains( cnColon );

    auto splitColonPair = [&cnColon]( const wxString& aLine, wxString& rKey, wxString& rVal )
    {
        int pos = aLine.Find( wxS( ": " ) );
        if( pos != wxNOT_FOUND )
        {
            rKey = aLine.Left( static_cast<size_t>( pos ) ).Strip( wxString::both );
            rVal = aLine.Mid( static_cast<size_t>( pos ) + 2 ).Strip( wxString::both );
            return;
        }

        int cnPos = aLine.Find( cnColon );
        if( cnPos != wxNOT_FOUND )
        {
            rKey = aLine.Left( static_cast<size_t>( cnPos ) ).Strip( wxString::both );
            rVal = aLine.Mid( static_cast<size_t>( cnPos ) + cnColon.Length() ).Strip( wxString::both );
            return;
        }

        rKey.Clear();
        rVal = aLine.Strip( wxString::both );
    };

    if( !aUpper.IsEmpty() && !aLower.IsEmpty() )
    {
        if( upperHasColon && lowerHasColon )
        {
            splitColonPair( aUpper, outPrimaryTitle, outPrimaryValue );
            splitColonPair( aLower, outSecondaryTitle, outSecondaryValue );
        }
        else
        {
            outPrimaryTitle = aUpper.Strip( wxString::both );
            outPrimaryValue = aLower.Strip( wxString::both );
        }
    }
    else if( !aUpper.IsEmpty() )
    {
        splitColonPair( aUpper, outPrimaryTitle, outPrimaryValue );
    }
    else if( !aLower.IsEmpty() )
    {
        splitColonPair( aLower, outPrimaryTitle, outPrimaryValue );
    }
}


static void refreshPartQuickInfo( MSG_PANEL_UX_STATE& aState )
{
    aState.partCode.Clear();
    aState.partQuery.Clear();
    aState.partModel.Clear();
    aState.partFootprint.Clear();
    aState.datasheetUrl.Clear();

    bool     hasRefDes = false;
    wxString fallbackValue;

    auto inspectPair = [&]( const wxString& aKeyRaw, const wxString& aValRaw )
    {
        wxString key = aKeyRaw.Strip( wxString::both );
        wxString val = aValRaw.Strip( wxString::both );

        if( val.IsEmpty() )
            return;

        wxString keyLower = key.Lower();

        // 1. Detect explicit datasheet URL
        if( ( key == wxString( L"\u6570\u636E\u624B\u518C" ) // 数据手册
              || keyLower == wxS( "datasheet" ) )
            && ( val.StartsWith( wxS( "http://" ) ) || val.StartsWith( wxS( "https://" ) ) ) )
        {
            aState.datasheetUrl = val;
        }

        // 2. Detect Reference / 位号 (identifies a component vs wire/track/via)
        if( key == wxString( L"\u4F4D\u53F7" ) // 位号
            || keyLower == wxS( "reference" )
            || keyLower == wxS( "ref" )
            || keyLower == wxS( "footprint" ) )
        {
            hasRefDes = true;
        }

        // 3. Detect LCSC / 编号
        if( key == wxString( L"\u7F16\u53F7" )             // 编号
            || key == wxString( L"\u4F9B\u5E94\u5546\u7F16\u53F7" ) // 供应商编号
            || key == wxString( L"\u5546\u57CE\u7F16\u53F7" )       // 商城编号
            || key == wxString( L"\u6599\u53F7" )                   // 料号
            || keyLower == wxS( "lcsc" )
            || keyLower == wxS( "lcsc part" )
            || keyLower == wxS( "supplier part" ) )
        {
            wxString code = extractStrictLcscCode( val );
            if( !code.IsEmpty() )
                aState.partCode = code;
            else if( aState.partCode.IsEmpty() && val != wxS( "~" ) )
                aState.partCode = val;
        }

        // 4. Also extract LCSC code embedded in LantuBOM:C52953270...
        if( aState.partCode.IsEmpty() )
        {
            wxString embedded = extractLcscCodeFromComposite( val );
            if( !embedded.IsEmpty() )
                aState.partCode = embedded;
        }

        // 5. Detect Model / MPN
        if( key == wxString( L"\u578B\u53F7" )                       // 型号
            || key == wxString( L"\u5236\u9020\u5546\u7F16\u53F7" )  // 制造商编号
            || keyLower == wxS( "mpn" )
            || keyLower == wxS( "part number" ) )
        {
            if( aState.partModel.IsEmpty() && val != wxS( "~" ) )
                aState.partModel = val;
        }

        // 6. Detect Value / 数值 as fallback keyword for non-LCSC components
        if( key == wxString( L"\u6570\u503C" ) // 数值
            || key == wxString( L"\u503C" )    // 值
            || keyLower == wxS( "value" ) )
        {
            if( fallbackValue.IsEmpty() && val != wxS( "~" ) )
                fallbackValue = val;
        }

        // 7. Detect Footprint / 封装 (for same-package alternative search)
        if( key == wxString( L"\u5C01\u88C5" )                 // 封装
            || key == wxString( L"\u5C01\u88C5\u89C4\u683C" )  // 封装规格
            || keyLower == wxS( "footprint" )
            || keyLower == wxS( "package" ) )
        {
            wxString cleanedFp = cleanFootprintForSearch( val );
            if( !cleanedFp.IsEmpty() && aState.partFootprint.IsEmpty() )
                aState.partFootprint = cleanedFp;
        }
    };

    for( const MSG_ITEM_GEOM& it : aState.geoms )
    {
        wxString t1, v1, t2, v2;
        parseMsgItemContent( it.upperText, it.lowerText, t1, v1, t2, v2 );
        inspectPair( t1, v1 );
        inspectPair( t2, v2 );
    }

    if( !aState.partCode.IsEmpty() )
    {
        aState.partQuery = aState.partCode;
    }
    else if( hasRefDes )
    {
        if( !aState.partModel.IsEmpty() )
            aState.partQuery = aState.partModel;
        else if( !fallbackValue.IsEmpty() )
            aState.partQuery = fallbackValue;
    }

    // If no explicit datasheet URL was provided in MsgPanel, synthesize LantuBOM OSS PDF URL for LCSC codes
    if( aState.datasheetUrl.IsEmpty() )
    {
        wxString strictLcsc = extractStrictLcscCode( aState.partCode );
        if( !strictLcsc.IsEmpty() )
        {
            aState.datasheetUrl = wxS( "https://oss.lantubom.com/libs/datasheet/" )
                                  + strictLcsc + wxS( "/" ) + strictLcsc + wxS( ".pdf" );
        }
    }
}


static std::vector<wxString> splitSpecTokens( const wxString& aText )
{
    std::vector<wxString> tokens;

    if( !aText.Contains( wxS( ";" ) ) && !aText.Contains( wxS( "|" ) ) )
        return tokens;

    wxString current;

    for( size_t i = 0; i < aText.Length(); ++i )
    {
        wxUniChar ch = aText[i];

        if( ch == ';' || ch == '|' )
        {
            wxString trimmed = current.Strip( wxString::both );
            if( !trimmed.IsEmpty() )
                tokens.push_back( trimmed );
            current.Clear();
        }
        else
        {
            current += ch;
        }
    }

    wxString last = current.Strip( wxString::both );
    if( !last.IsEmpty() )
        tokens.push_back( last );

    return tokens;
}


static void computeActionButtonRects( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState,
                                      wxRect& outDetailRect, wxRect& outDatasheetRect,
                                      int& outActionAreaW )
{
    outDetailRect    = wxRect();
    outDatasheetRect = wxRect();
    outActionAreaW   = 0;

    const bool hasDetail    = !aState.partQuery.IsEmpty();
    const bool hasDatasheet = !aState.datasheetUrl.IsEmpty();

    if( !hasDetail && !hasDatasheet )
        return;

    const wxSize sz = aPanel->GetClientSize();
    if( sz.x <= 0 || sz.y <= 0 )
        return;

    wxFont font = KIUI::GetControlFont( aPanel );

    const int padR    = aPanel->FromDIP( 8 );
    const int padL    = aPanel->FromDIP( 10 );
    const int gap     = aPanel->FromDIP( 6 );
    const int textPad = aPanel->FromDIP( 16 );
    const int btnH    = std::max( aPanel->FromDIP( 20 ), std::min( sz.y - aPanel->FromDIP( 6 ), aPanel->FromDIP( 26 ) ) );
    const int btnY    = std::max( 1, ( sz.y - btnH ) / 2 );

    int rightX = sz.x - padR;

    auto measureBtnW = [&]( const wxString& aLabel )
    {
        int tw = 0, th = 0;
        aPanel->GetTextExtent( aLabel, &tw, &th, nullptr, nullptr, &font );
        return tw + textPad;
    };

    if( hasDatasheet )
    {
        // 数据手册
        int w = measureBtnW( wxString( L"\u6570\u636E\u624B\u518C" ) );
        rightX -= w;
        outDatasheetRect = wxRect( rightX, btnY, w, btnH );
        rightX -= gap;
    }

    if( hasDetail )
    {
        // 器件详情
        int w = measureBtnW( wxString( L"\u5668\u4EF6\u8BE6\u60C5" ) );
        rightX -= w;
        outDetailRect = wxRect( rightX, btnY, w, btnH );
        rightX -= gap;
    }

    int leftMostBtnX = hasDetail ? outDetailRect.x : outDatasheetRect.x;
    outActionAreaW   = std::min( sz.x, std::max( 0, sz.x - leftMostBtnX + padL ) );
}


static int getContentRightX( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState )
{
    wxRect detailRect, dsRect;
    int    actionW = 0;
    computeActionButtonRects( aPanel, aState, detailRect, dsRect, actionW );
    return std::max( 0, aPanel->GetClientSize().x - actionW );
}


static int hitTestActionButton( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState, const wxPoint& aPt )
{
    wxRect detailRect, dsRect;
    int    actionW = 0;
    computeActionButtonRects( aPanel, aState, detailRect, dsRect, actionW );

    if( !detailRect.IsEmpty() && detailRect.Contains( aPt ) )
        return ACTION_BTN_DETAIL;

    if( !dsRect.IsEmpty() && dsRect.Contains( aPt ) )
        return ACTION_BTN_DATASHEET;

    return ACTION_BTN_NONE;
}


static int getMaxScrollX( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState )
{
    int availW = getContentRightX( aPanel, aState );

    if( availW <= 0 || aState.totalWidth <= availW )
        return 0;

    return aState.totalWidth - availW + aPanel->FromDIP( 28 );
}


static void clampScrollX( EDA_MSG_PANEL* aPanel, MSG_PANEL_UX_STATE& aState )
{
    int maxScroll = getMaxScrollX( aPanel, aState );

    if( aState.scrollX > maxScroll )
        aState.scrollX = maxScroll;

    if( aState.scrollX < 0 )
        aState.scrollX = 0;
}


static int hitTestNavButton( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState, const wxPoint& aPt )
{
    wxSize sz            = aPanel->GetClientSize();
    int    contentRightX = getContentRightX( aPanel, aState );
    int    navW          = aPanel->FromDIP( 22 );
    int    maxScroll     = getMaxScrollX( aPanel, aState );

    if( aPt.x < 0 || aPt.x >= contentRightX )
        return 0;

    if( aState.scrollX > 0 && wxRect( 0, 0, navW, sz.y ).Contains( aPt ) )
        return -1;

    if( maxScroll > 0 && aState.scrollX < maxScroll
        && wxRect( std::max( 0, contentRightX - navW ), 0, navW, sz.y ).Contains( aPt ) )
        return 1;

    return 0;
}


static int hitTestItem( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState, const wxPoint& aPt )
{
    wxSize sz            = aPanel->GetClientSize();
    int    contentRightX = getContentRightX( aPanel, aState );

    if( aPt.y < 0 || aPt.y > sz.y || aPt.x < 0 || aPt.x >= contentRightX )
        return -1;

    const int padHalf = aPanel->FromDIP( 6 );

    for( size_t i = 0; i < aState.geoms.size(); ++i )
    {
        int x0 = aState.geoms[i].x - aState.scrollX - padHalf;
        int x1 = x0 + aState.geoms[i].width;

        if( aPt.x >= x0 && aPt.x <= x1 )
            return static_cast<int>( i );
    }

    return -1;
}


static void updateHoverTooltip( EDA_MSG_PANEL* aPanel, const MSG_PANEL_UX_STATE& aState,
                                int aItemIndex, int aActionBtn )
{
    if( aActionBtn == ACTION_BTN_DETAIL )
    {
        // 点击查看 LantuBOM 云端完整参数、实物图与库存:
        aPanel->SetToolTip(
                wxString( L"\u70B9\u51FB\u67E5\u770B LantuBOM \u4E91\u7AEF\u5B8C\u6574\u53C2\u6570\u3001\u5B9E\u7269\u56FE\u4E0E\u5E93\u5B58: " )
                + aState.partQuery );
        return;
    }

    if( aActionBtn == ACTION_BTN_DATASHEET )
    {
        // 点击在默认浏览器中打开数据手册:
        aPanel->SetToolTip(
                wxString( L"\u70B9\u51FB\u5728\u9ED8\u8BA4\u6D4F\u89C8\u5668\u4E2D\u6253\u5F00\u6570\u636E\u624B\u518C: " )
                + aState.datasheetUrl );
        return;
    }

    if( aItemIndex < 0 || static_cast<size_t>( aItemIndex ) >= aState.geoms.size() )
    {
        aPanel->UnsetToolTip();
        return;
    }

    const MSG_ITEM_GEOM& item = aState.geoms[static_cast<size_t>( aItemIndex )];
    wxString title1, val1, title2, val2;
    parseMsgItemContent( item.upperText, item.lowerText, title1, val1, title2, val2 );

    wxString tip;
    if( !title1.IsEmpty() )
        tip += wxString( L"\u3010" ) + title1 + wxString( L"\u3011\n" );

    std::vector<wxString> tokens = splitSpecTokens( val1 );
    if( tokens.size() >= 2 )
    {
        for( const wxString& tk : tokens )
            tip += wxString( L"\u2022 " ) + tk + wxS( "\n" );
    }
    else if( !val1.IsEmpty() )
    {
        tip += val1 + wxS( "\n" );
    }

    if( !val2.IsEmpty() )
    {
        if( !title2.IsEmpty() )
            tip += wxS( "\n" ) + wxString( L"\u3010" ) + title2 + wxString( L"\u3011\n" );
        tip += val2 + wxS( "\n" );
    }

    // 提示: 右键复制 | 双击自由划选 | 滚轮左右滚动
    tip += wxString( L"\n\u63D0\u793A: \u53F3\u952E\u590D\u5236 | \u53CC\u51FB\u81EA\u7531\u5212\u9009 | \u6EDA\u8F6E\u5DE6\u53F3\u6EDA\u52A8" );
    aPanel->SetToolTip( tip );
}


static void showToast( EDA_MSG_PANEL* aPanel, MSG_PANEL_UX_STATE& aState, const wxString& aText )
{
    aState.toastText = aText;
    aPanel->Refresh();
    aState.toastTimer.StartOnce( 1400 );
}


static void showCopyToast( EDA_MSG_PANEL* aPanel, MSG_PANEL_UX_STATE& aState, const wxString& aCopiedText )
{
    // ✓ 已复制:
    showToast( aPanel, aState,
               wxString( L"\u2713 \u5DF2\u590D\u5236: " ) + truncateForMenuLabel( aCopiedText, 24 ) );
}


static void restoreCanvasFocus( EDA_MSG_PANEL* aPanel )
{
    wxWindow* parent = aPanel->GetParent();

    while( parent )
    {
        if( auto* edaFrame = dynamic_cast<EDA_BASE_FRAME*>( parent ) )
        {
            if( wxWindow* canvas = edaFrame->GetToolCanvas() )
                canvas->SetFocus();
            return;
        }

        parent = parent->GetParent();
    }
}


#if wxUSE_WEBVIEW
// =========================================================================
// LantuEDA: 独立的「元器件详情」内嵌 WebView 弹窗（不干扰按 A 键的选型放置列表）
// =========================================================================
class DIALOG_LANTU_PART_DETAIL : public wxDialog
{
public:
    static DIALOG_LANTU_PART_DETAIL* GetOrCreate( wxWindow* aDialogParent, EDA_BASE_FRAME* aOwnerFrame )
    {
        wxWindow* cacheKey = aOwnerFrame ? static_cast<wxWindow*>( aOwnerFrame ) : aDialogParent;
        auto&     cache    = getCache();
        auto      it       = cache.find( cacheKey );

        if( it != cache.end() && it->second )
        {
            it->second->SetOwnerFrame( aOwnerFrame );
            return it->second;
        }

        auto* dlg = new DIALOG_LANTU_PART_DETAIL( aDialogParent, aOwnerFrame, cacheKey );
        cache[cacheKey] = dlg;
        return dlg;
    }

    static void ShowForPart( EDA_MSG_PANEL* aMsgPanel, const MSG_PANEL_UX_STATE& aState )
    {
        if( aState.partQuery.IsEmpty() )
            return;

        EDA_BASE_FRAME* ownerFrame = findOwnerEdaFrame( aMsgPanel );
        wxWindow*       topParent  = wxGetTopLevelParent( aMsgPanel );
        wxWindow*       dlgParent  = topParent ? topParent : static_cast<wxWindow*>( aMsgPanel );

        DIALOG_LANTU_PART_DETAIL* dlg = GetOrCreate( dlgParent, ownerFrame );
        dlg->OpenPart( aState.partQuery, aState.partCode, aState.partModel,
                       aState.partFootprint, aState.datasheetUrl );
    }

    explicit DIALOG_LANTU_PART_DETAIL( wxWindow* aParent, EDA_BASE_FRAME* aOwnerFrame, wxWindow* aCacheKey ) :
            // 蓝兔智营 - 元器件详情
            wxDialog( aParent, wxID_ANY, wxString( L"\u84DD\u5154\u667A\u8425 - \u5143\u5668\u4EF6\u8BE6\u60C5" ),
                      wxDefaultPosition, wxSize( 1200, 800 ),
                      wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMAXIMIZE_BOX ),
            m_ownerKey( aCacheKey ),
            m_ownerFrame( aOwnerFrame ),
            m_webView( nullptr ),
            m_headerLabel( nullptr ),
            m_btnCurrentPart( nullptr ),
            m_btnSameFootprint( nullptr ),
            m_btnDatasheet( nullptr ),
            m_btnCopyCode( nullptr ),
            m_btnOpenBrowser( nullptr ),
            m_pageLoaded( false ),
            m_pageLoadFailed( false )
    {
        auto* rootSizer = new wxBoxSizer( wxVERTICAL );

        // 顶部快捷栏：当前器件信息 + 查当前料号 / 搜同封装 / 打开数据手册 / 复制编号 / 浏览器打开
        auto* topBar   = new wxPanel( this, wxID_ANY );
        auto* barSizer = new wxBoxSizer( wxHORIZONTAL );

        m_headerLabel = new wxStaticText( topBar, wxID_ANY, wxEmptyString );
        wxFont boldFont = m_headerLabel->GetFont();
        boldFont.SetWeight( wxFONTWEIGHT_BOLD );
        m_headerLabel->SetFont( boldFont );

        // 查当前料号 / 搜同封装 / 打开数据手册 (PDF) / 复制编号 / 浏览器打开
        m_btnCurrentPart   = new wxButton( topBar, wxID_ANY, wxString( L"\u67E5\u5F53\u524D\u6599\u53F7" ),
                                           wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT );
        m_btnSameFootprint = new wxButton( topBar, wxID_ANY, wxString( L"\u641C\u540C\u5C01\u88C5" ),
                                           wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT );
        m_btnDatasheet     = new wxButton( topBar, wxID_ANY, wxString( L"\u6253\u5F00\u6570\u636E\u624B\u518C (PDF)" ),
                                           wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT );
        m_btnCopyCode      = new wxButton( topBar, wxID_ANY, wxString( L"\u590D\u5236\u7F16\u53F7" ),
                                           wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT );
        m_btnOpenBrowser   = new wxButton( topBar, wxID_ANY, wxString( L"\u6D4F\u89C8\u5668\u6253\u5F00" ),
                                           wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT );

        barSizer->Add( m_headerLabel, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP( 8 ) );
        barSizer->Add( m_btnCurrentPart, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP( 6 ) );
        barSizer->Add( m_btnSameFootprint, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP( 6 ) );
        barSizer->Add( m_btnDatasheet, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP( 6 ) );
        barSizer->Add( m_btnCopyCode, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP( 6 ) );
        barSizer->Add( m_btnOpenBrowser, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP( 8 ) );

        topBar->SetSizer( barSizer );
        rootSizer->Add( topBar, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP( 6 ) );

        m_webView = wxWebView::New( this, wxID_ANY, wxS( "about:blank" ) );

        if( m_webView )
        {
            rootSizer->Add( m_webView, 1, wxEXPAND, 0 );
            m_webView->EnableAccessToDevTools( true );

            m_webView->AddScriptMessageHandler( wxS( "LantuEdaBridge" ) );
            Bind( wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &DIALOG_LANTU_PART_DETAIL::onWebMessage, this );

            Bind( wxEVT_WEBVIEW_NEWWINDOW, &DIALOG_LANTU_PART_DETAIL::onNewWindow, this );
            Bind( wxEVT_WEBVIEW_LOADED, &DIALOG_LANTU_PART_DETAIL::onWebLoaded, this );
            Bind( wxEVT_WEBVIEW_ERROR, &DIALOG_LANTU_PART_DETAIL::onWebError, this );
        }

        m_btnCurrentPart->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) {
            if( !m_partQuery.IsEmpty() )
                navigateToQuery( m_partQuery, true );
        } );

        m_btnSameFootprint->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) {
            if( !m_partFootprint.IsEmpty() )
                navigateToQuery( m_partFootprint, true );
        } );

        m_btnDatasheet->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) {
            if( !m_datasheetUrl.IsEmpty() )
                wxLaunchDefaultBrowser( m_datasheetUrl );
        } );

        m_btnCopyCode->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) {
            wxString toCopy = !m_partCode.IsEmpty() ? m_partCode : m_partQuery;
            copyStringToClipboard( toCopy );
        } );

        m_btnOpenBrowser->Bind( wxEVT_BUTTON, [this]( wxCommandEvent& ) {
            wxString targetUrl = !m_currentUrl.IsEmpty() ? m_currentUrl : buildLantuSearchUrl( m_partQuery );
            wxLaunchDefaultBrowser( targetUrl );
        } );

        Bind( wxEVT_CLOSE_WINDOW, &DIALOG_LANTU_PART_DETAIL::onCloseWindow, this );
        Bind( wxEVT_SHOW, &DIALOG_LANTU_PART_DETAIL::onShow, this );
        Bind( wxEVT_CHAR_HOOK, &DIALOG_LANTU_PART_DETAIL::onCharHook, this );

        if( m_ownerFrame && static_cast<wxWindow*>( m_ownerFrame ) != aParent )
        {
            m_ownerFrame->Bind( wxEVT_DESTROY, &DIALOG_LANTU_PART_DETAIL::onOwnerFrameDestroy, this );
        }

        SetSizer( rootSizer );
        CentreOnParent();
    }

    void SetOwnerFrame( EDA_BASE_FRAME* aOwnerFrame )
    {
        m_ownerFrame = aOwnerFrame;
    }

    ~DIALOG_LANTU_PART_DETAIL() override
    {
        if( m_ownerFrame && static_cast<wxWindow*>( m_ownerFrame ) != GetParent() )
            m_ownerFrame->Unbind( wxEVT_DESTROY, &DIALOG_LANTU_PART_DETAIL::onOwnerFrameDestroy, this );

        auto& cache = getCache();
        auto  it    = cache.find( m_ownerKey );

        if( it != cache.end() && it->second == this )
            cache.erase( it );
    }

    void OpenPart( const wxString& aQuery, const wxString& aPartCode, const wxString& aPartModel,
                   const wxString& aFootprint, const wxString& aDatasheetUrl )
    {
        m_partQuery     = aQuery.Strip( wxString::both );
        m_partCode      = aPartCode.Strip( wxString::both );
        m_partModel     = aPartModel.Strip( wxString::both );
        m_partFootprint = aFootprint.Strip( wxString::both );
        m_datasheetUrl  = aDatasheetUrl.Strip( wxString::both );

        // 拼接顶部标题文案
        wxString titleDesc;
        if( !m_partModel.IsEmpty() && !m_partCode.IsEmpty() && m_partModel != m_partCode )
            titleDesc = m_partModel + wxS( " (" ) + m_partCode + wxS( ")" );
        else
            titleDesc = m_partQuery;

        if( !m_partFootprint.IsEmpty() )
            titleDesc += wxS( "  |  " ) + m_partFootprint;

        // 当前器件:
        m_headerLabel->SetLabel( wxString( L"\u5F53\u524D\u5668\u4EF6: " ) + titleDesc );
        m_btnSameFootprint->Show( !m_partFootprint.IsEmpty() );
        m_btnDatasheet->Show( !m_datasheetUrl.IsEmpty() );
        Layout();

        if( !m_webView )
        {
            wxLaunchDefaultBrowser( buildLantuSearchUrl( m_partQuery ) );
            return;
        }

        navigateToQuery( m_partQuery, false );

        if( !IsShown() )
            Show();

        if( IsIconized() )
            Iconize( false );

        Raise();
    }

private:
    static std::unordered_map<wxWindow*, DIALOG_LANTU_PART_DETAIL*>& getCache()
    {
        static auto* s_cache = new std::unordered_map<wxWindow*, DIALOG_LANTU_PART_DETAIL*>();
        return *s_cache;
    }

    void navigateToQuery( const wxString& aQuery, bool aForceReload )
    {
        wxString cleanQuery = aQuery.Strip( wxString::both );
        if( cleanQuery.IsEmpty() || !m_webView )
            return;

        wxString targetUrl = buildLantuSearchUrl( cleanQuery );
        m_pendingQuery     = cleanQuery;
        m_currentUrl       = targetUrl;

        wxString curUrl = m_webView->GetCurrentURL();
        bool onSearchPage = m_pageLoaded && !m_pageLoadFailed
                            && curUrl.Contains( wxS( "lantubom.com/search" ) );

        if( !aForceReload && onSearchPage && cleanQuery == m_lastExecutedQuery )
            return;

        if( onSearchPage )
        {
            // 已停留在商城搜索页：直接原地触发 React 搜索，无需整页刷新
            runAutoSearchScript( cleanQuery );
            m_lastExecutedQuery = cleanQuery;
        }
        else
        {
            m_pageLoadFailed    = false;
            m_lastExecutedQuery = cleanQuery;
            m_webView->LoadURL( targetUrl );
        }
    }

    void runAutoSearchScript( const wxString& aQuery )
    {
        if( !m_webView || aQuery.IsEmpty() )
            return;

        wxString escapedKw = escapeJsStringLiteral( aQuery );

        // 兼容 React/Next.js 受控输入框：若页面未通过 URL 参数自动填入，则自动填入并点击搜索按钮
        wxString js = wxString::Format(
                wxS( "(function(){"
                     "var kw='%s';"
                     "var tries=0;"
                     "function trigger(){"
                     "  tries++;"
                     "  var inputs=Array.prototype.slice.call(document.querySelectorAll('input'));"
                     "  var target=null;"
                     "  for(var i=0;i<inputs.length;i++){"
                     "    var el=inputs[i];"
                     "    var t=(el.type||'text').toLowerCase();"
                     "    if(t!=='text'&&t!=='search') continue;"
                     "    var r=el.getBoundingClientRect();"
                     "    if(r.width<60||r.height<14) continue;"
                     "    target=el;"
                     "  }"
                     "  if(!target){ if(tries<12) setTimeout(trigger,200); return; }"
                     "  if(window.__lantuDetailAutoKw===kw && target.value.trim()===kw) return;"
                     "  window.__lantuDetailAutoKw=kw;"
                     "  var setter=Object.getOwnPropertyDescriptor(window.HTMLInputElement.prototype,'value');"
                     "  if(setter&&setter.set) setter.set.call(target,kw); else target.value=kw;"
                     "  target.dispatchEvent(new Event('input',{bubbles:true}));"
                     "  target.dispatchEvent(new Event('change',{bubbles:true}));"
                     "  setTimeout(function(){"
                     "    var scope=target.closest('form')||target.parentElement;"
                     "    var btn=null;"
                     "    while(scope&&!btn){"
                     "      var btns=scope.querySelectorAll('button');"
                     "      for(var j=0;j<btns.length;j++){"
                     "        var txt=(btns[j].innerText||btns[j].textContent||'').trim();"
                     "        if(txt.indexOf('\\u641C\\u7D22')>=0||btns[j].type==='submit'){ btn=btns[j]; break; }"
                     "      }"
                     "      scope=scope.parentElement;"
                     "    }"
                     "    if(btn){ btn.click(); }"
                     "    else{"
                     "      target.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',code:'Enter',keyCode:13,which:13,bubbles:true}));"
                     "      target.dispatchEvent(new KeyboardEvent('keyup',{key:'Enter',code:'Enter',keyCode:13,which:13,bubbles:true}));"
                     "    }"
                     "  },80);"
                     "}"
                     "trigger();"
                     "})();" ),
                escapedKw );

        m_webView->RunScript( js );
    }

    void onOwnerFrameDestroy( wxWindowDestroyEvent& aEvent )
    {
        if( m_ownerFrame && aEvent.GetWindow() == static_cast<wxWindow*>( m_ownerFrame ) )
        {
            auto& cache = getCache();
            auto  it    = cache.find( m_ownerKey );
            if( it != cache.end() && it->second == this )
                cache.erase( it );

            m_ownerFrame = nullptr;
            Hide();
            Destroy();
        }

        aEvent.Skip();
    }

    void onWebMessage( wxWebViewEvent& aEvent )
    {
        if( aEvent.GetMessageHandler() != wxS( "LantuEdaBridge" ) && !aEvent.GetMessageHandler().IsEmpty() )
            return;

        wxString msg = aEvent.GetString();

        if( !msg.Contains( wxS( "place_symbol" ) ) )
            return;

        bool handled = false;

        if( m_ownerFrame )
        {
            wxThreadEvent placeEvt( wxEVT_THREAD, kLantuDetailPlaceEventId );
            placeEvt.SetString( msg );
            handled = m_ownerFrame->GetEventHandler()->ProcessEvent( placeEvt );
        }

        if( handled )
        {
            Hide();

            if( m_ownerFrame )
            {
                if( wxWindow* canvas = m_ownerFrame->GetToolCanvas() )
                    canvas->SetFocus();
            }
        }
        else
        {
            // 当前不在原理图编辑界面，请切换到原理图后再放置元器件。 / 提示
            wxMessageBox(
                    wxString( L"\u5F53\u524D\u4E0D\u5728\u539F\u7406\u56FE\u7F16\u8F91\u754C\u9762\uFF0C\u8BF7\u5207\u6362\u5230\u539F\u7406\u56FE\u540E\u518D\u653E\u7F6E\u5143\u5668\u4EF6\u3002" ),
                    wxString( L"\u63D0\u793A" ), wxOK | wxICON_INFORMATION, this );
        }
    }

    void onNewWindow( wxWebViewEvent& aEvent )
    {
        wxLaunchDefaultBrowser( aEvent.GetURL() );
        aEvent.Veto();
    }

    void onWebLoaded( wxWebViewEvent& aEvent )
    {
        wxString url = aEvent.GetURL();

        if( !url.IsEmpty() && url != wxS( "about:blank" ) )
        {
            m_pageLoaded     = true;
            m_pageLoadFailed = false;

            if( !m_pendingQuery.IsEmpty() )
            {
                wxString kw = m_pendingQuery;
                CallAfter( [this, kw]() {
                    runAutoSearchScript( kw );
                } );
            }
        }

        aEvent.Skip();
    }

    void onWebError( wxWebViewEvent& aEvent )
    {
        m_pageLoadFailed = true;
        aEvent.Skip();
    }

    void onCloseWindow( wxCloseEvent& )
    {
        Hide();
    }

    void onShow( wxShowEvent& aEvent )
    {
        if( aEvent.IsShown() && m_webView )
        {
            CallAfter( [this]() {
                if( IsShown() && m_webView )
                {
                    Layout();
                    SendSizeEvent();
                    m_webView->Refresh();
                    m_webView->SetFocus();
                }
            } );
        }

        aEvent.Skip();
    }

    void onCharHook( wxKeyEvent& aEvent )
    {
        if( aEvent.GetKeyCode() == WXK_ESCAPE )
        {
            Hide();
            return;
        }

        aEvent.Skip();
    }

    wxWindow*       m_ownerKey;
    EDA_BASE_FRAME* m_ownerFrame;
    wxWebView*      m_webView;
    wxStaticText* m_headerLabel;
    wxButton*     m_btnCurrentPart;
    wxButton*     m_btnSameFootprint;
    wxButton*     m_btnDatasheet;
    wxButton*     m_btnCopyCode;
    wxButton*     m_btnOpenBrowser;

    wxString      m_partQuery;
    wxString      m_partCode;
    wxString      m_partModel;
    wxString      m_partFootprint;
    wxString      m_datasheetUrl;
    wxString      m_pendingQuery;
    wxString      m_lastExecutedQuery;
    wxString      m_currentUrl;
    bool          m_pageLoaded;
    bool          m_pageLoadFailed;
};
#endif // wxUSE_WEBVIEW


static void triggerPartDetailAction( EDA_MSG_PANEL* aPanel, MSG_PANEL_UX_STATE& aState )
{
    if( aState.partQuery.IsEmpty() )
        return;

#if wxUSE_WEBVIEW
    DIALOG_LANTU_PART_DETAIL::ShowForPart( aPanel, aState );
#else
    wxLaunchDefaultBrowser( buildLantuSearchUrl( aState.partQuery ) );
    restoreCanvasFocus( aPanel );
#endif
}


static void triggerDatasheetAction( EDA_MSG_PANEL* aPanel, MSG_PANEL_UX_STATE& aState )
{
    if( aState.datasheetUrl.IsEmpty() )
        return;

    wxLaunchDefaultBrowser( aState.datasheetUrl );
    // ✓ 已打开数据手册
    showToast( aPanel, aState, wxString( L"\u2713 \u5DF2\u6253\u5F00\u6570\u636E\u624B\u518C" ) );
    restoreCanvasFocus( aPanel );
}


static void showSelectableTextDialog( EDA_MSG_PANEL* aPanel, MSG_PANEL_UX_STATE& aState, int aItemIndex )
{
    if( aState.geoms.empty() )
        return;

    wxString fullContent;
    long     selStart = 0;
    long     selEnd   = 0;

    if( aItemIndex >= 0 && static_cast<size_t>( aItemIndex ) < aState.geoms.size() )
    {
        const MSG_ITEM_GEOM& target = aState.geoms[static_cast<size_t>( aItemIndex )];
        wxString t1, v1, t2, v2;
        parseMsgItemContent( target.upperText, target.lowerText, t1, v1, t2, v2 );

        fullContent = v1;
        selStart    = 0;
        selEnd      = static_cast<long>( v1.Length() );

        if( !v2.IsEmpty() )
            fullContent += wxS( "\r\n" ) + v2;

        // -------- 全部属性 --------
        fullContent += wxString( L"\r\n\r\n-------- \u5168\u90E8\u5C5E\u6027 --------\r\n" );
    }

    for( const MSG_ITEM_GEOM& it : aState.geoms )
    {
        wxString t1, v1, t2, v2;
        parseMsgItemContent( it.upperText, it.lowerText, t1, v1, t2, v2 );

        if( !t1.IsEmpty() )
            fullContent += t1 + wxS( ": " ) + v1 + wxS( "\r\n" );
        else if( !v1.IsEmpty() )
            fullContent += v1 + wxS( "\r\n" );

        if( !v2.IsEmpty() )
            fullContent += ( t2.IsEmpty() ? wxString() : wxString( t2 + wxS( ": " ) ) ) + v2 + wxS( "\r\n" );
    }

    wxWindow* topParent = wxGetTopLevelParent( aPanel );
    // 属性详情 (可自由划选并复制)
    wxDialog  dlg( topParent ? topParent : aPanel, wxID_ANY,
                   wxString( L"\u5C5E\u6027\u8BE6\u60C5 (\u53EF\u81EA\u7531\u5212\u9009\u5E76\u590D\u5236)" ),
                   wxDefaultPosition, aPanel->FromDIP( wxSize( 560, 320 ) ),
                   wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER );

    auto* mainSizer = new wxBoxSizer( wxVERTICAL );
    auto* textCtrl  = new wxTextCtrl( &dlg, wxID_ANY, fullContent, wxDefaultPosition, wxDefaultSize,
                                      wxTE_MULTILINE | wxTE_READONLY | wxHSCROLL );
    textCtrl->SetFont( KIUI::GetControlFont( aPanel ) );

    auto* btnSizer = new wxBoxSizer( wxHORIZONTAL );
    // 复制选中内容 / 关闭
    auto* copyBtn  = new wxButton( &dlg, wxID_ANY, wxString( L"\u590D\u5236\u9009\u4E2D\u5185\u5BB9" ) );
    auto* closeBtn = new wxButton( &dlg, wxID_CANCEL, wxString( L"\u5173\u95ED" ) );

    copyBtn->Bind( wxEVT_BUTTON, [aPanel, &aState, textCtrl, &dlg]( wxCommandEvent& ) {
        wxString sel = textCtrl->GetStringSelection();
        if( sel.IsEmpty() )
            sel = textCtrl->GetValue();
        copyStringToClipboard( sel );
        showCopyToast( aPanel, aState, sel );
        dlg.EndModal( wxID_OK );
    } );

    btnSizer->AddStretchSpacer( 1 );
    btnSizer->Add( copyBtn, 0, wxRIGHT, aPanel->FromDIP( 8 ) );
    btnSizer->Add( closeBtn, 0 );

    mainSizer->Add( textCtrl, 1, wxEXPAND | wxALL, aPanel->FromDIP( 10 ) );
    mainSizer->Add( btnSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, aPanel->FromDIP( 10 ) );

    dlg.SetSizer( mainSizer );
    dlg.CentreOnParent();

    textCtrl->SetFocus();
    if( selEnd > selStart )
        textCtrl->SetSelection( selStart, selEnd );

    dlg.ShowModal();
    restoreCanvasFocus( aPanel );
}

} // namespace


BEGIN_EVENT_TABLE( EDA_MSG_PANEL, wxPanel )
    EVT_DPI_CHANGED( EDA_MSG_PANEL::OnDPIChanged )
    EVT_SIZE( EDA_MSG_PANEL::OnSize )
    EVT_PAINT( EDA_MSG_PANEL::OnPaint )
END_EVENT_TABLE()


EDA_MSG_PANEL::EDA_MSG_PANEL( wxWindow* aParent, int aId, const wxPoint& aPosition,
                              const wxSize& aSize, long style, const wxString& name ) :
        wxPanel( aParent, aId, aPosition, aSize, style, name )
{
    SetFont( KIUI::GetStatusFont( this ) );
    SetBackgroundColour( wxSystemSettings::GetColour( wxSYS_COLOUR_BTNFACE ) );
    SetBackgroundStyle( wxBG_STYLE_PAINT );

    m_last_x = 0;

    updateFontSize();
    InvalidateBestSize();

    MSG_PANEL_UX_STATE& initState = getUxState( this );

    Bind( wxEVT_MOTION,
          [this]( wxMouseEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              wxPoint             pt = aEvent.GetPosition();

              if( st.isDragging && aEvent.LeftIsDown() )
              {
                  int dx = pt.x - st.dragStartX;
                  if( std::abs( dx ) > FromDIP( 3 ) )
                  {
                      st.scrollX = st.dragStartScrollX - dx;
                      clampScrollX( this, st );
                      Refresh();
                      return;
                  }
              }

              int actionHit = hitTestActionButton( this, st, pt );
              int navHit    = ( actionHit == ACTION_BTN_NONE ) ? hitTestNavButton( this, st, pt ) : 0;
              int itemHit   = ( actionHit == ACTION_BTN_NONE && navHit == 0 ) ? hitTestItem( this, st, pt ) : -1;

              if( actionHit != st.hoverActionBtn || navHit != st.hoverNavBtn || itemHit != st.hoverIndex )
              {
                  st.hoverActionBtn = actionHit;
                  st.hoverNavBtn    = navHit;
                  st.hoverIndex     = itemHit;

                  bool clickable = ( actionHit != ACTION_BTN_NONE || navHit != 0 || itemHit >= 0 );
                  SetCursor( clickable ? wxCursor( wxCURSOR_HAND ) : wxNullCursor );
                  updateHoverTooltip( this, st, itemHit, actionHit );
                  Refresh();
              }
          } );

    Bind( wxEVT_LEAVE_WINDOW,
          [this]( wxMouseEvent& )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              st.isDragging       = false;
              st.pressedActionBtn = ACTION_BTN_NONE;

              if( st.hoverIndex != -1 || st.hoverNavBtn != 0 || st.hoverActionBtn != ACTION_BTN_NONE )
              {
                  st.hoverIndex     = -1;
                  st.hoverNavBtn    = 0;
                  st.hoverActionBtn = ACTION_BTN_NONE;
                  SetCursor( wxNullCursor );
                  UnsetToolTip();
                  Refresh();
              }
          } );

    Bind( wxEVT_LEFT_DOWN,
          [this]( wxMouseEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              wxPoint             pt = aEvent.GetPosition();

              int actionHit = hitTestActionButton( this, st, pt );
              if( actionHit != ACTION_BTN_NONE )
              {
                  st.pressedActionBtn = actionHit;
                  st.isDragging       = false;
                  Refresh();
                  return;
              }

              int navHit = hitTestNavButton( this, st, pt );
              if( navHit != 0 )
              {
                  st.scrollX += navHit * FromDIP( 220 );
                  clampScrollX( this, st );
                  Refresh();
                  return;
              }

              st.selectedIndex    = hitTestItem( this, st, pt );
              st.isDragging       = true;
              st.dragStartX       = pt.x;
              st.dragStartScrollX = st.scrollX;

              SetFocus();
              Refresh();
          } );

    Bind( wxEVT_LEFT_UP,
          [this]( wxMouseEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              st.isDragging = false;

              if( st.pressedActionBtn != ACTION_BTN_NONE )
              {
                  int pressed   = st.pressedActionBtn;
                  int actionHit = hitTestActionButton( this, st, aEvent.GetPosition() );
                  st.pressedActionBtn = ACTION_BTN_NONE;
                  Refresh();

                  if( actionHit == pressed )
                  {
                      if( pressed == ACTION_BTN_DETAIL )
                          triggerPartDetailAction( this, st );
                      else if( pressed == ACTION_BTN_DATASHEET )
                          triggerDatasheetAction( this, st );
                  }
              }
          } );

    Bind( wxEVT_LEFT_DCLICK,
          [this]( wxMouseEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              wxPoint             pt = aEvent.GetPosition();

              if( hitTestActionButton( this, st, pt ) != ACTION_BTN_NONE )
                  return;

              int idx = hitTestItem( this, st, pt );

              if( idx >= 0 )
              {
                  st.selectedIndex = idx;
                  Refresh();
                  showSelectableTextDialog( this, st, idx );
              }
          } );

    Bind( wxEVT_RIGHT_DOWN,
          [this]( wxMouseEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              if( st.geoms.empty() )
                  return;

              int idx = hitTestItem( this, st, aEvent.GetPosition() );
              if( idx >= 0 )
                  st.selectedIndex = idx;
              else if( st.selectedIndex < 0 )
                  st.selectedIndex = 0;

              Refresh();

              wxMenu menu;
              constexpr int ID_OPEN_PART_DETAIL   = 10000;
              constexpr int ID_OPEN_DATASHEET     = 10006;
              constexpr int ID_COPY_PRIMARY_VAL   = 10001;
              constexpr int ID_COPY_PRIMARY_PAIR  = 10002;
              constexpr int ID_COPY_SECONDARY_VAL = 10003;
              constexpr int ID_COPY_ALL_ITEMS     = 10004;
              constexpr int ID_OPEN_SELECT_DLG    = 10005;
              constexpr int ID_COPY_TOKEN_BASE    = 10100;

              if( !st.partQuery.IsEmpty() )
              {
                  // 查看云端器件详情 (xxx)...
                  menu.Append( ID_OPEN_PART_DETAIL,
                               wxString( L"\u67E5\u770B\u4E91\u7AEF\u5668\u4EF6\u8BE6\u60C5 (" )
                                       + truncateForMenuLabel( st.partQuery, 24 ) + wxS( ")..." ) );
              }

              if( !st.datasheetUrl.IsEmpty() )
              {
                  // 打开数据手册 (PDF)
                  menu.Append( ID_OPEN_DATASHEET, wxString( L"\u6253\u5F00\u6570\u636E\u624B\u518C (PDF)" ) );
              }

              if( menu.GetMenuItemCount() > 0 )
                  menu.AppendSeparator();

              wxString title1, val1, title2, val2;
              if( st.selectedIndex >= 0 && static_cast<size_t>( st.selectedIndex ) < st.geoms.size() )
              {
                  const MSG_ITEM_GEOM& cur = st.geoms[static_cast<size_t>( st.selectedIndex )];
                  parseMsgItemContent( cur.upperText, cur.lowerText, title1, val1, title2, val2 );
              }

              std::vector<wxString> subTokens = splitSpecTokens( val1 );

              if( !val1.IsEmpty() )
              {
                  // 复制 "xxx" / 复制<标题> "xxx"
                  wxString labelPrefix = title1.IsEmpty()
                          ? wxString( L"\u590D\u5236 \"" )
                          : ( wxString( L"\u590D\u5236" ) + title1 + wxS( " \"" ) );
                  menu.Append( ID_COPY_PRIMARY_VAL,
                               labelPrefix + truncateForMenuLabel( val1 ) + wxS( "\"" ) );

                  if( !title1.IsEmpty() )
                  {
                      // 复制带标题 "xxx"
                      menu.Append( ID_COPY_PRIMARY_PAIR,
                                   wxString( L"\u590D\u5236\u5E26\u6807\u9898 \"" )
                                           + truncateForMenuLabel( title1 + wxS( ": " ) + val1 ) + wxS( "\"" ) );
                  }
              }

              if( !val2.IsEmpty() )
              {
                  wxString secPrefix = title2.IsEmpty()
                          ? wxString( L"\u590D\u5236 \"" )
                          : ( wxString( L"\u590D\u5236" ) + title2 + wxS( " \"" ) );
                  menu.Append( ID_COPY_SECONDARY_VAL,
                               secPrefix + truncateForMenuLabel( val2 ) + wxS( "\"" ) );
              }

              std::vector<wxString> tokenPureValues;
              if( subTokens.size() >= 2 )
              {
                  auto* subMenu = new wxMenu();
                  int   maxSub  = std::min<int>( static_cast<int>( subTokens.size() ), 25 );

                  for( int i = 0; i < maxSub; ++i )
                  {
                      const wxString& tk = subTokens[static_cast<size_t>( i )];
                      wxString pureVal = tk;
                      if( tk.Contains( wxS( ":" ) ) )
                          pureVal = tk.AfterFirst( ':' ).Strip( wxString::both );

                      tokenPureValues.push_back( pureVal.IsEmpty() ? tk : pureVal );
                      subMenu->Append( ID_COPY_TOKEN_BASE + i, truncateForMenuLabel( tk, 48 ) );
                  }

                  // 复制单项参数
                  menu.AppendSubMenu( subMenu, wxString( L"\u590D\u5236\u5355\u9879\u53C2\u6570" ) );
              }

              if( menu.GetMenuItemCount() > 0 )
                  menu.AppendSeparator();

              // 复制整行全部属性 / 查看/划选完整文本...
              menu.Append( ID_COPY_ALL_ITEMS, wxString( L"\u590D\u5236\u6574\u884C\u5168\u90E8\u5C5E\u6027" ) );
              menu.Append( ID_OPEN_SELECT_DLG, wxString( L"\u67E5\u770B/\u5212\u9009\u5B8C\u6574\u6587\u672C..." ) );

              menu.Bind( wxEVT_MENU, [&]( wxCommandEvent& aMenuEvt ) {
                  int id = aMenuEvt.GetId();

                  if( id == ID_OPEN_PART_DETAIL )
                  {
                      CallAfter( [this]() {
                          MSG_PANEL_UX_STATE& laterSt = getUxState( this );
                          triggerPartDetailAction( this, laterSt );
                      } );
                  }
                  else if( id == ID_OPEN_DATASHEET )
                  {
                      triggerDatasheetAction( this, st );
                  }
                  else if( id == ID_COPY_PRIMARY_VAL )
                  {
                      copyStringToClipboard( val1 );
                      showCopyToast( this, st, val1 );
                  }
                  else if( id == ID_COPY_PRIMARY_PAIR )
                  {
                      wxString pairStr = title1 + wxS( ": " ) + val1;
                      copyStringToClipboard( pairStr );
                      showCopyToast( this, st, pairStr );
                  }
                  else if( id == ID_COPY_SECONDARY_VAL )
                  {
                      copyStringToClipboard( val2 );
                      showCopyToast( this, st, val2 );
                  }
                  else if( id == ID_COPY_ALL_ITEMS )
                  {
                      wxString allStr;
                      for( const MSG_ITEM_GEOM& it : st.geoms )
                      {
                          wxString k1, x1, k2, x2;
                          parseMsgItemContent( it.upperText, it.lowerText, k1, x1, k2, x2 );

                          wxString seg = k1.IsEmpty() ? x1 : wxString( k1 + wxS( ": " ) + x1 );
                          if( !seg.IsEmpty() )
                          {
                              if( !allStr.IsEmpty() )
                                  allStr += wxS( " | " );
                              allStr += seg;
                          }
                          if( !x2.IsEmpty() )
                          {
                              if( !allStr.IsEmpty() )
                                  allStr += wxS( " | " );
                              allStr += k2.IsEmpty() ? x2 : wxString( k2 + wxS( ": " ) + x2 );
                          }
                      }
                      copyStringToClipboard( allStr );
                      showCopyToast( this, st, wxString( L"\u5168\u90E8\u5C5E\u6027" ) );
                  }
                  else if( id == ID_OPEN_SELECT_DLG )
                  {
                      int targetIdx = st.selectedIndex;
                      CallAfter( [this, targetIdx]() {
                          MSG_PANEL_UX_STATE& laterSt = getUxState( this );
                          showSelectableTextDialog( this, laterSt, targetIdx );
                      } );
                  }
                  else if( id >= ID_COPY_TOKEN_BASE
                           && id < ID_COPY_TOKEN_BASE + static_cast<int>( tokenPureValues.size() ) )
                  {
                      const wxString& chosen = tokenPureValues[static_cast<size_t>( id - ID_COPY_TOKEN_BASE )];
                      copyStringToClipboard( chosen );
                      showCopyToast( this, st, chosen );
                  }
              } );

              PopupMenu( &menu, aEvent.GetPosition() );
              restoreCanvasFocus( this );
          } );

    Bind( wxEVT_MOUSEWHEEL,
          [this]( wxMouseEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              if( getMaxScrollX( this, st ) <= 0 )
                  return;

              int step = FromDIP( 90 );
              if( aEvent.GetWheelRotation() > 0 )
                  st.scrollX -= step;
              else if( aEvent.GetWheelRotation() < 0 )
                  st.scrollX += step;

              clampScrollX( this, st );
              Refresh();
          } );

    Bind( wxEVT_KEY_DOWN,
          [this]( wxKeyEvent& aEvent )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );

              if( aEvent.ControlDown() && ( aEvent.GetKeyCode() == 'C' || aEvent.GetKeyCode() == 'c' ) )
              {
                  if( st.selectedIndex >= 0 && static_cast<size_t>( st.selectedIndex ) < st.geoms.size() )
                  {
                      const MSG_ITEM_GEOM& cur = st.geoms[static_cast<size_t>( st.selectedIndex )];
                      wxString t1, v1, t2, v2;
                      parseMsgItemContent( cur.upperText, cur.lowerText, t1, v1, t2, v2 );

                      if( !v1.IsEmpty() )
                      {
                          copyStringToClipboard( v1 );
                          showCopyToast( this, st, v1 );
                          restoreCanvasFocus( this );
                          return;
                      }
                  }
              }

              restoreCanvasFocus( this );
              aEvent.Skip();
          } );

    Bind( wxEVT_TIMER,
          [this]( wxTimerEvent& )
          {
              MSG_PANEL_UX_STATE& st = getUxState( this );
              st.toastText.Clear();
              Refresh();
          },
          initState.toastTimer.GetId() );
}


EDA_MSG_PANEL::~EDA_MSG_PANEL()
{
    auto it = s_uxStates.find( this );

    if( it != s_uxStates.end() )
    {
        if( it->second->toastTimer.IsRunning() )
            it->second->toastTimer.Stop();

        s_uxStates.erase( it );
    }
}


void EDA_MSG_PANEL::updateFontSize()
{
    wxFont font = KIUI::GetControlFont( this );
    GetTextExtent( wxS( "W" ), &m_fontSize.x, &m_fontSize.y, nullptr, nullptr, &font );
}


wxSize EDA_MSG_PANEL::DoGetBestSize() const
{
    return wxSize( wxDefaultCoord, 2 * m_fontSize.y + 4 );
}


wxSize EDA_MSG_PANEL::DoGetBestClientSize() const
{
    return wxPanel::DoGetBestClientSize();
}


void EDA_MSG_PANEL::OnDPIChanged( wxDPIChangedEvent& aEvent )
{
    updateFontSize();
    rebuildItems();
    InvalidateBestSize();
    Refresh();

    aEvent.Skip();
}


void EDA_MSG_PANEL::rebuildItems()
{
    MSG_PANEL_UX_STATE& state = getUxState( this );
    state.geoms.clear();
    state.totalWidth = 0;
    m_last_x = 0;

    for( MSG_PANEL_ITEM& item : m_Items )
        updateItemPos( item );

    refreshPartQuickInfo( state );
    clampScrollX( this, state );
}


void EDA_MSG_PANEL::OnSize( wxSizeEvent& aEvent )
{
    rebuildItems();
    Refresh();
    aEvent.Skip();
}


void EDA_MSG_PANEL::OnPaint( wxPaintEvent& )
{
    MSG_PANEL_UX_STATE& state = getUxState( this );

    if( state.geoms.size() != m_Items.size() )
        rebuildItems();

    wxAutoBufferedPaintDC dc( this );

    erase( &dc );

    wxSize   clientSz = GetClientSize();
    wxColour bgColor  = wxSystemSettings::GetColour( wxSYS_COLOUR_BTNFACE );
    bool     isDark   = ( 0.299 * bgColor.Red() + 0.587 * bgColor.Green() + 0.114 * bgColor.Blue() ) < 128.0;

    dc.SetPen( wxPen( isDark ? wxColour( 65, 70, 78 ) : wxColour( 214, 220, 228 ), 1 ) );
    dc.DrawLine( 0, 0, clientSz.x, 0 );

    wxFont baseFont = KIUI::GetControlFont( this );
    dc.SetFont( baseFont );
    dc.SetBackgroundMode( wxTRANSPARENT );

    wxTopLevelWindow* tlw      = dynamic_cast<wxTopLevelWindow*>( wxGetTopLevelParent( this ) );
    bool              isActive = ( !tlw || tlw->IsActive() );

    wxColour labelColor = !isActive
            ? wxSystemSettings::GetColour( wxSYS_COLOUR_GRAYTEXT )
            : ( isDark ? wxColour( 162, 172, 188 ) : wxColour( 96, 106, 122 ) );
    wxColour valueColor = !isActive
            ? wxSystemSettings::GetColour( wxSYS_COLOUR_GRAYTEXT )
            : wxSystemSettings::GetColour( wxSYS_COLOUR_WINDOWTEXT );
    wxColour sepColor   = isDark ? wxColour( 64, 68, 76 ) : wxColour( 220, 225, 232 );

    wxRect detailRect, datasheetRect;
    int    actionAreaW = 0;
    computeActionButtonRects( this, state, detailRect, datasheetRect, actionAreaW );
    const int contentRightX = std::max( 0, clientSz.x - actionAreaW );

    const int padHalf = FromDIP( 6 );

    // 1. 仅在 [0, contentRightX] 区域内绘制可滚动属性与左右翻页箭头，杜绝遮挡右侧快捷按钮
    if( contentRightX > 0 && clientSz.y > 1 )
    {
        dc.SetClippingRegion( 0, 1, contentRightX, clientSz.y - 1 );

        for( size_t i = 0; i < state.geoms.size(); ++i )
        {
            const MSG_ITEM_GEOM& item = state.geoms[i];
            int drawX = item.x - state.scrollX;

            if( drawX + item.width < 0 || drawX > contentRightX )
                continue;

            wxRect cellRect( drawX - padHalf, FromDIP( 2 ), item.width, clientSz.y - FromDIP( 4 ) );

            bool isSel   = ( static_cast<int>( i ) == state.selectedIndex );
            bool isHover = ( static_cast<int>( i ) == state.hoverIndex );

            if( isSel )
            {
                dc.SetBrush( wxBrush( isDark ? wxColour( 38, 76, 132 ) : wxColour( 212, 230, 252 ) ) );
                dc.SetPen( wxPen( isDark ? wxColour( 78, 144, 242 ) : wxColour( 48, 118, 226 ), 1 ) );
                dc.DrawRoundedRectangle( cellRect, 4 );
            }
            else if( isHover )
            {
                dc.SetBrush( wxBrush( isDark ? wxColour( 48, 62, 84 ) : wxColour( 228, 238, 252 ) ) );
                dc.SetPen( wxPen( isDark ? wxColour( 76, 108, 156 ) : wxColour( 178, 206, 244 ), 1 ) );
                dc.DrawRoundedRectangle( cellRect, 4 );
            }
            else if( i > 0 )
            {
                dc.SetPen( wxPen( sepColor, 1 ) );
                dc.DrawLine( cellRect.x, FromDIP( 5 ), cellRect.x, clientSz.y - FromDIP( 5 ) );
            }

            bool isPureHeaderValue = !item.upperText.IsEmpty() && !item.lowerText.IsEmpty()
                    && !item.upperText.Contains( wxS( ": " ) );

            if( !item.upperText.IsEmpty() )
            {
                dc.SetTextForeground( isPureHeaderValue ? labelColor : valueColor );
                dc.DrawText( item.upperText, drawX, item.upperY );
            }

            if( !item.lowerText.IsEmpty() )
            {
                dc.SetTextForeground( valueColor );
                dc.DrawText( item.lowerText, drawX, item.lowerY );
            }
        }

        int maxScroll = getMaxScrollX( this, state );
        int navW      = FromDIP( 22 );

        auto drawNavArrow = [&]( const wxRect& aRect, const wxString& aArrow, bool aHovered )
        {
            dc.SetBrush( wxBrush( aHovered
                                          ? ( isDark ? wxColour( 58, 92, 148 ) : wxColour( 208, 226, 250 ) )
                                          : ( isDark ? wxColour( 42, 46, 54 ) : wxColour( 236, 240, 246 ) ) ) );
            dc.SetPen( wxPen( isDark ? wxColour( 82, 92, 108 ) : wxColour( 192, 202, 216 ), 1 ) );
            dc.DrawRectangle( aRect );

            dc.SetTextForeground( isDark ? wxColour( 220, 230, 245 ) : wxColour( 28, 88, 185 ) );
            wxSize tsz = dc.GetTextExtent( aArrow );
            dc.DrawText( aArrow,
                         aRect.x + ( aRect.width - tsz.x ) / 2,
                         aRect.y + ( aRect.height - tsz.y ) / 2 );
        };

        if( state.scrollX > 0 )
        {
            wxRect leftBtn( 0, 1, navW, clientSz.y - 1 );
            drawNavArrow( leftBtn, wxString( L"\u25C0" ), state.hoverNavBtn == -1 );
        }

        if( maxScroll > 0 && state.scrollX < maxScroll )
        {
            wxRect rightBtn( std::max( 0, contentRightX - navW ), 1, navW, clientSz.y - 1 );
            drawNavArrow( rightBtn, wxString( L"\u25B6" ), state.hoverNavBtn == 1 );
        }

        dc.DestroyClippingRegion();
    }

    // 2. 绘制右侧固定「器件详情」「数据手册」快捷按钮区
    if( actionAreaW > 0 )
    {
        // 用面板底色铺平按钮区并画左侧细分隔线
        dc.SetBrush( wxBrush( bgColor ) );
        dc.SetPen( *wxTRANSPARENT_PEN );
        dc.DrawRectangle( contentRightX, 1, actionAreaW, std::max( 0, clientSz.y - 1 ) );

        dc.SetPen( wxPen( sepColor, 1 ) );
        dc.DrawLine( contentRightX, FromDIP( 4 ), contentRightX, clientSz.y - FromDIP( 4 ) );

        auto drawPillButton = [&]( const wxRect& aRect, const wxString& aLabel,
                                   bool aPrimary, bool aHovered, bool aPressed )
        {
            if( aRect.IsEmpty() )
                return;

            wxColour fillCol, borderCol, textCol;

            if( aPrimary )
            {
                if( aPressed )
                {
                    fillCol   = isDark ? wxColour( 42, 92, 190 ) : wxColour( 29, 78, 216 );
                    borderCol = fillCol;
                    textCol   = *wxWHITE;
                }
                else if( aHovered )
                {
                    fillCol   = isDark ? wxColour( 59, 118, 232 ) : wxColour( 37, 99, 235 );
                    borderCol = fillCol;
                    textCol   = *wxWHITE;
                }
                else
                {
                    fillCol   = isDark ? wxColour( 46, 86, 168 ) : wxColour( 235, 243, 255 );
                    borderCol = isDark ? wxColour( 88, 142, 240 ) : wxColour( 130, 174, 245 );
                    textCol   = isDark ? wxColour( 230, 240, 255 ) : wxColour( 24, 86, 200 );
                }
            }
            else
            {
                if( aPressed )
                {
                    fillCol   = isDark ? wxColour( 64, 72, 86 ) : wxColour( 212, 222, 238 );
                    borderCol = isDark ? wxColour( 116, 128, 148 ) : wxColour( 148, 166, 194 );
                    textCol   = isDark ? *wxWHITE : wxColour( 24, 42, 74 );
                }
                else if( aHovered )
                {
                    fillCol   = isDark ? wxColour( 56, 64, 78 ) : wxColour( 232, 238, 248 );
                    borderCol = isDark ? wxColour( 104, 118, 140 ) : wxColour( 162, 180, 208 );
                    textCol   = isDark ? wxColour( 240, 244, 250 ) : wxColour( 28, 52, 92 );
                }
                else
                {
                    fillCol   = isDark ? wxColour( 46, 50, 58 ) : wxColour( 248, 250, 252 );
                    borderCol = isDark ? wxColour( 82, 88, 100 ) : wxColour( 194, 204, 218 );
                    textCol   = isDark ? wxColour( 218, 226, 238 ) : wxColour( 52, 64, 84 );
                }
            }

            dc.SetBrush( wxBrush( fillCol ) );
            dc.SetPen( wxPen( borderCol, 1 ) );
            dc.DrawRoundedRectangle( aRect, 4 );

            dc.SetTextForeground( textCol );
            wxSize tsz = dc.GetTextExtent( aLabel );
            dc.DrawText( aLabel,
                         aRect.x + ( aRect.width - tsz.x ) / 2,
                         aRect.y + ( aRect.height - tsz.y ) / 2 );
        };

        if( !detailRect.IsEmpty() )
        {
            // 器件详情
            drawPillButton( detailRect, wxString( L"\u5668\u4EF6\u8BE6\u60C5" ), true,
                            state.hoverActionBtn == ACTION_BTN_DETAIL,
                            state.pressedActionBtn == ACTION_BTN_DETAIL );
        }

        if( !datasheetRect.IsEmpty() )
        {
            // 数据手册
            drawPillButton( datasheetRect, wxString( L"\u6570\u636E\u624B\u518C" ), false,
                            state.hoverActionBtn == ACTION_BTN_DATASHEET,
                            state.pressedActionBtn == ACTION_BTN_DATASHEET );
        }
    }

    // 3. 绘制轻提示胶囊（自动避让右侧按钮区与翻页箭头）
    if( !state.toastText.IsEmpty() )
    {
        int    maxScroll = getMaxScrollX( this, state );
        int    navW      = FromDIP( 22 );
        wxSize tsz       = dc.GetTextExtent( state.toastText );
        int    tw        = tsz.x + FromDIP( 20 );
        int    th        = std::min( clientSz.y - FromDIP( 4 ), tsz.y + FromDIP( 8 ) );
        int    tx        = std::max( FromDIP( 8 ),
                                     contentRightX - tw - ( maxScroll > 0 ? navW + FromDIP( 8 ) : FromDIP( 12 ) ) );
        int    ty        = ( clientSz.y - th ) / 2;

        dc.SetBrush( wxBrush( wxColour( 24, 96, 208 ) ) );
        dc.SetPen( *wxTRANSPARENT_PEN );
        dc.DrawRoundedRectangle( tx, ty, tw, th, 4 );

        dc.SetTextForeground( *wxWHITE );
        dc.DrawText( state.toastText, tx + FromDIP( 10 ), ty + ( th - tsz.y ) / 2 );
    }
}


void EDA_MSG_PANEL::updateItemPos( MSG_PANEL_ITEM& item )
{
    wxFont   font      = KIUI::GetControlFont( this );
    wxString upperText = item.GetUpperText();
    wxString lowerText = item.GetLowerText();
    wxSize   drawSize  = GetClientSize();

    int upperW = 0, upperH = 0;
    int lowerW = 0, lowerH = 0;

    if( !upperText.IsEmpty() )
        GetTextExtent( upperText, &upperW, &upperH, nullptr, nullptr, &font );

    if( !lowerText.IsEmpty() )
        GetTextExtent( lowerText, &lowerW, &lowerH, nullptr, nullptr, &font );

    int contentW = std::max( upperW, lowerW );
    int extraPad = std::max( FromDIP( 16 ), ( item.GetPadding() * m_fontSize.x ) / 2 );

    if( m_last_x == 0 )
        m_last_x = std::max( m_fontSize.x, FromDIP( 10 ) );

    item.m_X = m_last_x;

    int totalTextH = m_fontSize.y * 2 + FromDIP( 2 );
    int topStart   = std::max( FromDIP( 1 ), ( drawSize.y - totalTextH ) / 2 );

    item.m_UpperY = topStart;
    item.m_LowerY = topStart + m_fontSize.y + FromDIP( 1 );

    int itemWidth = contentW + extraPad;
    m_last_x += itemWidth + FromDIP( 4 );

    MSG_PANEL_UX_STATE& state = getUxState( this );
    MSG_ITEM_GEOM       geom;
    geom.x         = item.m_X;
    geom.width     = itemWidth;
    geom.upperY    = item.m_UpperY;
    geom.lowerY    = item.m_LowerY;
    geom.upperText = upperText;
    geom.lowerText = lowerText;
    state.geoms.push_back( std::move( geom ) );
    state.totalWidth = m_last_x;
}


void EDA_MSG_PANEL::AppendMessage( const wxString& aUpperText, const wxString& aLowerText, int aPadding )
{
    MSG_PANEL_ITEM item( aUpperText, aLowerText, aPadding );

    updateItemPos( item );
    m_Items.push_back( item );

    MSG_PANEL_UX_STATE& state = getUxState( this );
    refreshPartQuickInfo( state );
    clampScrollX( this, state );

    Refresh();
}


void EDA_MSG_PANEL::showItem( wxDC& aDC, const MSG_PANEL_ITEM& aItem )
{
    COLOR4D           color;
    wxTopLevelWindow* tlw = dynamic_cast<wxTopLevelWindow*>( wxGetTopLevelParent( this ) );

    if( tlw && !tlw->IsActive() )
        color = wxSystemSettings::GetColour( wxSYS_COLOUR_GRAYTEXT );
    else
        color = wxSystemSettings::GetColour( wxSYS_COLOUR_WINDOWTEXT );

    aDC.SetTextForeground( color.ToColour() );

    int scrollOffset = getUxState( this ).scrollX;

    if( !aItem.m_UpperText.IsEmpty() )
        aDC.DrawText( aItem.m_UpperText, aItem.m_X - scrollOffset, aItem.m_UpperY );

    if( !aItem.m_LowerText.IsEmpty() )
        aDC.DrawText( aItem.m_LowerText, aItem.m_X - scrollOffset, aItem.m_LowerY );
}


void EDA_MSG_PANEL::EraseMsgBox()
{
    m_Items.clear();
    m_last_x = 0;

    MSG_PANEL_UX_STATE& state = getUxState( this );
    state.geoms.clear();
    state.totalWidth       = 0;
    state.scrollX          = 0;
    state.hoverIndex       = -1;
    state.selectedIndex    = -1;
    state.hoverNavBtn      = 0;
    state.hoverActionBtn   = ACTION_BTN_NONE;
    state.pressedActionBtn = ACTION_BTN_NONE;
    state.isDragging       = false;
    state.partCode.Clear();
    state.partQuery.Clear();
    state.partModel.Clear();
    state.partFootprint.Clear();
    state.datasheetUrl.Clear();

    UnsetToolTip();
    Refresh();
}


void EDA_MSG_PANEL::erase( wxDC* aDC )
{
    wxSize   size  = GetClientSize();
    wxColour color = wxSystemSettings::GetColour( wxSYS_COLOUR_BTNFACE );

    aDC->SetPen( wxPen( color ) );
    aDC->SetBrush( wxBrush( color, wxBRUSHSTYLE_SOLID ) );
    aDC->DrawRectangle( 0, 0, size.x, size.y );
}


std::optional<wxString> GetMsgPanelDisplayUuid( const KIID& aKiid )
{
    const static int        showUuids = ADVANCED_CFG::GetCfg().m_MsgPanelShowUuids;
    std::optional<wxString> uuid;

    if( showUuids > 0 )
    {
        uuid = aKiid.AsString();

        if( showUuids == 2 )
            uuid = uuid->SubString( 0, 7 );
    }

    return uuid;
}
