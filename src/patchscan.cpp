// patch plan import (see patchscan.h): table reconstruction, parsing, library matching, channel suggestions, Claude API
#include "patchscan.h"
#include "common.h"
#include "../third_party/stb_image.h"
#include "../third_party/stb_image_write.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

namespace ls
{
//================================================================ images
bool ScanLoadImage( const std::string& path, ScanImage& out )
{
	out      = ScanImage();
	out.path = path;
	std::vector< uint8_t > bytes;
	if( !ReadFile( path, bytes ) || bytes.empty() )
	{
		out.err = "cannot read file";
		return false;
	}
	int w = 0, h = 0, n = 0;
	unsigned char* px = stbi_load_from_memory( bytes.data(), (int)bytes.size(), &w, &h, &n, 4 );
	if( !px )
	{
		out.err = stbi_failure_reason() ? stbi_failure_reason() : "unknown image format";
		return false;
	}
	out.w = w;
	out.h = h;
	out.rgba.assign( px, px + (size_t)w * h * 4 );
	stbi_image_free( px );
	return true;
}

//================================================================ text helpers
namespace
{
//lower case ASCII, German umlauts folded (UTF-8), only letters and digits kept
std::string Compact( const std::string& s )
{
	std::string t;
	t.reserve( s.size() );
	for( size_t i = 0; i < s.size(); ++i )
	{
		unsigned char c = (unsigned char)s[ i ];
		if( c == 0xC3 && i + 1 < s.size() )
		{
			unsigned char n = (unsigned char)s[ ++i ];
			if( n == 0xA4 || n == 0x84 ) t += 'a';
			else if( n == 0xB6 || n == 0x96 ) t += 'o';
			else if( n == 0xBC || n == 0x9C ) t += 'u';
			else if( n == 0x9F ) t += "ss";
			continue;
		}
		if( c >= 0x80 ) continue;
		if( isalnum( c ) ) t += (char)tolower( c );
	}
	return t;
}
//words: lower case, split at anything that is not a letter / digit
std::vector< std::string > Tokens( const std::string& s )
{
	std::vector< std::string > r;
	std::string cur;
	for( size_t i = 0; i <= s.size(); ++i )
	{
		unsigned char c = i < s.size() ? (unsigned char)s[ i ] : ' ';
		if( c >= 0x80 || isalnum( c ) ) cur += (char)( c < 0x80 ? tolower( c ) : c );
		else if( !cur.empty() ) { r.push_back( Compact( cur ) ); cur.clear(); }
	}
	r.erase( std::remove( r.begin(), r.end(), std::string() ), r.end() );
	return r;
}
bool IsDigits( const std::string& s ) { return !s.empty() && std::all_of( s.begin(), s.end(), []( char c ) { return c >= '0' && c <= '9'; } ); }
//OCR confusions inside numbers / model names
std::string FoldOcr( std::string s )
{
	for( char& c : s )
	{
		if( c == 'o' ) c = '0';
		else if( c == 'i' || c == 'l' ) c = '1';
	}
	return s;
}
int Lev( const std::string& a, const std::string& b )
{
	const size_t n = a.size(), m = b.size();
	std::vector< int > p( m + 1 ), q( m + 1 );
	for( size_t j = 0; j <= m; ++j ) p[ j ] = (int)j;
	for( size_t i = 1; i <= n; ++i )
	{
		q[ 0 ] = (int)i;
		for( size_t j = 1; j <= m; ++j )
			q[ j ] = std::min( { p[ j ] + 1, q[ j - 1 ] + 1, p[ j - 1 ] + ( a[ i - 1 ] == b[ j - 1 ] ? 0 : 1 ) } );
		std::swap( p, q );
	}
	return p[ m ];
}
float Ratio( const std::string& a, const std::string& b )
{
	if( a.empty() || b.empty() ) return 0;
	return 1.0f - (float)Lev( a, b ) / (float)std::max( a.size(), b.size() );
}
//model names: "MKII" == "MK2", "Mark 2"; filler words removed
std::string ModelKey( const std::string& s )
{
	std::string c = Compact( s );
	auto rep      = [ & ]( const char* a, const char* b ) {
		size_t p;
		while( ( p = c.find( a ) ) != std::string::npos ) c.replace( p, strlen( a ), b );
	};
	rep( "mkiii", "mk3" );
	rep( "mkii", "mk2" );
	rep( "mark2", "mk2" );
	rep( "fullcolour", "fc" );
	rep( "fullcolor", "fc" );
	return c;
}
}//namespace

std::string ScanFoldDigits( const std::string& s )
{
	std::string t;
	for( char c : s )
	{
		switch( c )
		{
		case 'O': case 'o': case 'D': case 'Q': t += '0'; break;
		case 'l': case 'I': case 'i': case '|': case '!': t += '1'; break;
		case 'S': case 's': t += '5'; break;
		case 'B': t += '8'; break;
		case 'Z': case 'z': t += '2'; break;
		default: t += c;
		}
	}
	return t;
}
float ScanSimilarity( const std::string& a, const std::string& b )
{
	const std::string ca = ModelKey( a ), cb = ModelKey( b );
	if( ca.empty() || cb.empty() ) return 0;
	float r = std::max( Ratio( ca, cb ), Ratio( FoldOcr( ca ), FoldOcr( cb ) ) );
	//one contains the other (plan without manufacturer, library name with extra words)
	const std::string &s = ca.size() < cb.size() ? ca : cb, &l = ca.size() < cb.size() ? cb : ca;
	if( s.size() >= 4 && ( l.find( s ) != std::string::npos || FoldOcr( l ).find( FoldOcr( s ) ) != std::string::npos ) )
		r = std::max( r, 0.75f + 0.25f * (float)s.size() / (float)l.size() );
	return r;
}

//================================================================ field parsing
bool ScanParseAddress( const std::string& raw, int& universe, int& address )
{
	universe = 0;
	address  = 0;
	const std::string& s = raw;
	bool anyDigit        = false;
	for( char c : s ) anyDigit = anyDigit || isdigit( (unsigned char)c );
	if( !anyDigit ) return false;
	//letters that look like digits (O, l, I, |) count as digits when they are not part of a word ("l-O51" = 1-051, "Uni 3" stays)
	auto letter = [ & ]( int i ) { return i >= 0 && i < (int)s.size() && isalpha( (unsigned char)s[ i ] ); };
	std::vector< std::string > groups;
	std::string cur;
	for( int i = 0; i <= (int)s.size(); ++i )
	{
		const char c = i < (int)s.size() ? s[ i ] : ' ';
		if( isdigit( (unsigned char)c ) ) { cur += c; continue; }
		if( c && strchr( "OoDlI|", c ) && !letter( i - 1 ) && !letter( i + 1 ) )
		{
			cur += ScanFoldDigits( std::string( 1, c ) );
			continue;
		}
		if( !cur.empty() ) { groups.push_back( cur ); cur.clear(); }
	}
	if( groups.empty() || groups.size() > 4 ) return false;
	for( auto& g : groups )
		if( g.size() > 5 ) return false;
	if( groups.size() == 1 )
	{
		int n = atoi( groups[ 0 ].c_str() );
		if( n < 1 ) return false;
		if( n <= 512 ) { address = n; return true; }
		if( n > 512 * 64 ) return false;
		universe = ( n - 1 ) / 512 + 1;//absolute address
		address  = ( n - 1 ) % 512 + 1;
		return true;
	}
	//"1-051", "1.051", "1/51", "U1 51", Art-Net "0.0.1:51" -> the last two
	const int u = atoi( groups[ groups.size() - 2 ].c_str() ), a = atoi( groups.back().c_str() );
	if( a < 1 || a > 512 || u < 0 || u > 32767 ) return false;
	universe = std::max( 1, u );//"0.51": universe 0 in Art-Net counting = the first one
	address  = a;
	return true;
}
int ScanParseFootprint( const std::string& mode )
{
	std::string m = Compact( mode );
	if( m.empty() ) return 0;
	if( IsDigits( m ) ) { int n = atoi( m.c_str() ); return n >= 1 && n <= 128 ? n : 0; }
	//OCR: "Ich" / "lch" / "|ch" = 1ch, "Ilch" = 11ch (only the whole cell, "Dich" stays text)
	{
		size_t k = 0;
		while( k < m.size() && strchr( "il|1", m[ k ] ) ) ++k;
		if( k >= 1 && k <= 2 && m.compare( k, std::string::npos, "ch" ) == 0 ) return k == 1 ? 1 : 11;
	}
	//number followed by ch / kanal / channel / chan / k / c
	for( size_t i = 0; i < m.size(); ++i )
	{
		if( !isdigit( (unsigned char)m[ i ] ) ) continue;
		size_t j = i;
		while( j < m.size() && isdigit( (unsigned char)m[ j ] ) ) ++j;
		const std::string num = m.substr( i, j - i ), rest = m.substr( j );
		const bool unit = rest.rfind( "ch", 0 ) == 0 || rest.rfind( "kan", 0 ) == 0 || rest.rfind( "chan", 0 ) == 0 || rest == "k" || rest.rfind( "kch", 0 ) == 0 || rest == "c";
		const bool before = i >= 2 && ( m.compare( i - 2, 2, "ch" ) == 0 ) && j == m.size();
		if( unit || before )
		{
			int n = atoi( num.c_str() );
			if( n >= 1 && n <= 128 ) return n;
		}
		i = j;
	}
	return 0;
}

//================================================================ table reconstruction
namespace
{
enum Field { FNone = -1, FId, FType, FMode, FName, FAddr, FUni, FIgnore, FCount };
Field HeaderField( const std::string& word )
{
	const std::string c = Compact( word );
	if( c.size() < 1 ) return FNone;
	static const char* idw[]   = { "id", "nr", "no", "fid", "geratenr", "geratnr", "geratenummer", "nummer", "fixtureid", "fixid", "unit", "chan", "channel", "kanal", "number", "num", "fix" };
	static const char* typew[] = { "typ", "type", "geratetyp", "gerat", "fixturetype", "fixture", "model", "modell", "profil", "profile", "lampe", "device", "scheinwerfer", "scheinwerf", "geratetype", "lamptype" };
	static const char* modew[] = { "modus", "mode", "dmxmode", "kanale", "channels", "chs", "personality", "footprint" };
	static const char* namew[] = { "name", "label", "bezeichnung", "beschreibung", "description", "notiz", "note", "notes" };
	static const char* addrw[] = { "adresse", "address", "addr", "adr", "dmx", "patch", "start", "startadresse", "dmxadresse", "dmxaddress", "startaddress" };
	static const char* uniw[]  = { "universe", "universum", "univ", "uni", "line", "port", "linie" };
	static const char* ignw[]  = { "pan", "tilt", "invertiert", "inverted", "invert", "inverti", "rdm", "position", "pos", "layer", "gruppe", "group", "swap", "x", "y", "z", "farbe", "color", "rotation", "rot", "hinweis" };
	auto in = [ & ]( const char* const* l, size_t n ) { for( size_t i = 0; i < n; ++i ) if( c == l[ i ] ) return true; return false; };
	if( in( modew, sizeof( modew ) / sizeof( *modew ) ) ) return FMode;
	if( in( typew, sizeof( typew ) / sizeof( *typew ) ) || c.find( "typ" ) != std::string::npos ) return FType;
	if( in( idw, sizeof( idw ) / sizeof( *idw ) ) || ( c.size() > 3 && ( c.compare( c.size() - 2, 2, "nr" ) == 0 ) ) ) return FId;
	if( in( namew, sizeof( namew ) / sizeof( *namew ) ) ) return FName;
	if( in( addrw, sizeof( addrw ) / sizeof( *addrw ) ) || c.find( "adress" ) != std::string::npos || c.find( "address" ) != std::string::npos ) return FAddr;
	if( in( uniw, sizeof( uniw ) / sizeof( *uniw ) ) ) return FUni;
	if( in( ignw, sizeof( ignw ) / sizeof( *ignw ) ) || c.rfind( "invert", 0 ) == 0 ) return FIgnore;
	return FNone;
}
struct Line
{
	std::vector< ScanWord > w;
	float yc = 0, h = 0, y0 = 0, y1 = 0;
};
struct Cell
{
	std::string text;
	float x0 = 0, x1 = 0;
	float Xc() const { return ( x0 + x1 ) * 0.5f; }
};
float Median( std::vector< float > v )
{
	if( v.empty() ) return 0;
	std::nth_element( v.begin(), v.begin() + v.size() / 2, v.end() );
	return v[ v.size() / 2 ];
}
bool LooksAddress( const std::string& s )
{
	int u, a;
	std::string c = s;
	bool sep      = false;
	for( char ch : c )
		if( ch == '-' || ch == '.' || ch == '/' || ch == ':' || (unsigned char)ch >= 0x80 || ch == ' ' ) sep = true;
	return sep && ScanParseAddress( s, u, a ) && u > 0;
}
struct Col { Field f; float x0, x1; };
//a number cell ("12", OCR "l2"): its value, else -1
int CellInt( const std::string& s )
{
	const std::string c = Compact( ScanFoldDigits( s ) );
	return IsDigits( c ) && c.size() <= 5 ? atoi( c.c_str() ) : -1;
}
//no header: the columns are found over all rows (cells stacked at the same x), then named by what is in them,
//so their order does not matter: an address with separator ("1-051") anywhere, a mode ("8ch"), two number
//columns (the one counting up in steps of 1 is the lamp number, the other the address, absolute "563" too),
//a small repeating number column = universe, two text columns (the one with repeated values = type, the other = name)
std::vector< Col > ColumnsByContent( const std::vector< std::vector< Cell > >& rowCells, float mh )
{
	struct CC { float x0, x1; std::vector< std::string > t; };
	std::vector< CC > cc;
	int rows = 0;
	for( auto& cs : rowCells )
	{
		if( cs.size() < 2 ) continue;
		++rows;
		for( auto& c : cs )
		{
			int best = -1;
			float bo = 0;
			for( int k = 0; k < (int)cc.size(); ++k )
			{
				const float o = std::min( c.x1, cc[ k ].x1 ) - std::max( c.x0, cc[ k ].x0 );
				if( o > bo ) { bo = o; best = k; }
			}
			if( best < 0 )
				for( int k = 0; k < (int)cc.size(); ++k )
					if( fabsf( c.Xc() - ( cc[ k ].x0 + cc[ k ].x1 ) * 0.5f ) < mh * 1.5f ) { best = k; break; }
			if( best < 0 ) { cc.push_back( { c.x0, c.x1, { c.text } } ); continue; }
			cc[ best ].x0 = std::min( cc[ best ].x0, c.x0 );
			cc[ best ].x1 = std::max( cc[ best ].x1, c.x1 );
			cc[ best ].t.push_back( c.text );
		}
	}
	std::sort( cc.begin(), cc.end(), []( const CC& a, const CC& b ) { return a.x0 < b.x0; } );
	const int n = (int)cc.size();
	std::vector< Field > f( n, FIgnore );
	if( rows < 1 ) return {};
	//what each column holds
	struct St { float addr = 0, num = 0, foot = 0, text = 0, step1 = 0, rep = 0, endDigit = 0; int maxv = 0, distinct = 0; bool up = true; };
	std::vector< St > st( n );
	for( int k = 0; k < n; ++k )
	{
		St& s = st[ k ];
		const auto& t = cc[ k ].t;
		if( (int)t.size() < std::max( 1, rows * 3 / 10 ) ) continue;//a few stray cells: not a column
		std::vector< int > v;
		std::set< std::string > ds;
		int steps = 0, ones = 0, ups = 0;
		for( auto& x : t )
		{
			const int iv = CellInt( x );
			if( LooksAddress( x ) ) s.addr += 1;
			if( iv >= 0 ) { s.num += 1; v.push_back( iv ); s.maxv = std::max( s.maxv, iv ); }
			else if( ScanParseFootprint( x ) > 0 ) s.foot += 1;
			bool letter = false;
			for( char ch : x ) letter = letter || isalpha( (unsigned char)ch ) || (unsigned char)ch >= 0x80;
			if( letter && iv < 0 && ScanParseFootprint( x ) <= 0 ) s.text += 1;
			if( !x.empty() && isdigit( (unsigned char)x.back() ) && letter ) s.endDigit += 1;
			ds.insert( Compact( x ) );
		}
		for( size_t i = 1; i < v.size(); ++i )
		{
			++steps;
			ones += v[ i ] - v[ i - 1 ] == 1;
			ups += v[ i ] >= v[ i - 1 ];
		}
		const float m = (float)t.size();
		s.addr /= m; s.num /= m; s.foot /= m; s.text /= m; s.endDigit /= m;
		s.step1    = steps ? (float)ones / steps : 0;
		s.up       = !steps || ups >= steps * 0.9f;
		s.distinct = (int)ds.size();
		s.rep      = 1.0f - (float)ds.size() / m;//share of repeated values
	}
	auto pick = [ & ]( auto score ) {
		int best = -1;
		float bs = 0;
		for( int k = 0; k < n; ++k )
			if( f[ k ] == FIgnore )
			{
				const float s = score( st[ k ] );
				if( s > bs ) { bs = s; best = k; }
			}
		return best;
	};
	int k;
	if( ( k = pick( []( const St& s ) { return s.addr >= 0.5f ? s.addr : 0.0f; } ) ) >= 0 ) f[ k ] = FAddr;
	if( ( k = pick( []( const St& s ) { return s.foot >= 0.5f ? s.foot : 0.0f; } ) ) >= 0 ) f[ k ] = FMode;
	const bool addrSep = std::find( f.begin(), f.end(), FAddr ) != f.end();
	//number columns
	std::vector< int > nums;
	for( int i = 0; i < n; ++i )
		if( f[ i ] == FIgnore && st[ i ].num >= 0.7f ) nums.push_back( i );
	//universe: small values, mostly repeated, never going down (only next to a plain address column)
	if( !addrSep && nums.size() >= 2 )
		for( int i : nums )
		{
			const St& s = st[ i ];
			if( s.maxv <= 64 && s.rep >= 0.5f && s.up && s.step1 < 0.5f ) { f[ i ] = FUni; break; }
		}
	nums.erase( std::remove_if( nums.begin(), nums.end(), [ & ]( int i ) { return f[ i ] != FIgnore; } ), nums.end() );
	if( nums.size() >= 2 )
	{
		//the lamp number counts up in steps of 1; equal: the left one (usual order)
		int id = nums[ 0 ];
		for( int i : nums )
			if( st[ i ].step1 > st[ id ].step1 + 0.2f ) id = i;
		f[ id ] = FId;
		if( !addrSep )
		{
			int ad = -1;
			for( int i : nums )
				if( i != id && ( ad < 0 || st[ i ].maxv > st[ ad ].maxv ) ) ad = i;
			if( ad >= 0 ) f[ ad ] = FAddr;
		}
	}
	else if( nums.size() == 1 )
	{
		const St& s = st[ nums[ 0 ] ];
		//one number column: lamp number when it counts 1, 2, 3 ... (or an address column exists), else the address
		if( addrSep || ( s.step1 >= 0.6f && s.maxv <= std::max( 16, (int)cc[ nums[ 0 ] ].t.size() * 3 ) ) ) f[ nums[ 0 ] ] = FId;
		else f[ nums[ 0 ] ] = FAddr;
	}
	//text columns: type repeats (several lamps of one kind), the name is unique per lamp ("Front 1", "Spot L")
	std::vector< int > texts;
	for( int i = 0; i < n; ++i )
		if( f[ i ] == FIgnore && st[ i ].text >= 0.6f ) texts.push_back( i );
	if( texts.size() == 1 ) f[ texts[ 0 ] ] = FType;
	else if( texts.size() >= 2 )
	{
		int ty = texts[ 0 ];
		for( int i : texts )
		{
			const float d = st[ i ].rep - st[ ty ].rep;
			if( d > 0.15f || ( fabsf( d ) <= 0.15f && st[ i ].endDigit + 0.3f < st[ ty ].endDigit ) ) ty = i;
		}
		f[ ty ] = FType;
		int nm = -1;
		for( int i : texts )
			if( i != ty && ( nm < 0 || st[ i ].rep < st[ nm ].rep ) ) nm = i;
		if( nm >= 0 ) f[ nm ] = FName;
	}
	std::vector< Col > cols;
	for( int i = 0; i < n; ++i ) cols.push_back( { f[ i ], cc[ i ].x0, cc[ i ].x1 } );
	return cols;
}
}//namespace

void ScanMergeRow( ScanResult& res, ScanRow&& r )
{
	++res.rowsRead;
	for( auto& o : res.rows )
	{
		//same lamp: same number, or (one of them without number) same address and a similar type
		const bool same = ( r.id > 0 && o.id == r.id ) ||
		                  ( ( r.id <= 0 || o.id <= 0 ) && r.address > 0 && o.address == r.address && o.universe == r.universe && ScanSimilarity( o.type, r.type ) > 0.7f );
		if( !same ) continue;
		++res.duplicates;
		std::vector< std::pair< int, float > > seen = o.seen;
		seen.insert( seen.end(), r.seen.begin(), r.seen.end() );
		const bool differs = ( o.address && r.address && ( o.address != r.address || o.universe != r.universe ) ) || Compact( o.type ) != Compact( r.type );
		if( r.quality > o.quality || ( o.id <= 0 && r.id > 0 ) )
		{
			if( differs ) r.warn.push_back( "In zwei Bildern verschieden gelesen" );
			o = std::move( r );
		}
		else if( differs && r.quality == o.quality )
			o.warn.push_back( "In zwei Bildern verschieden gelesen" );
		o.seen = seen;
		return;
	}
	if( r.seen.empty() ) r.seen.push_back( { r.img, r.y } );
	res.rows.push_back( std::move( r ) );
}

void ScanParseWords( const std::vector< ScanWord >& words, int img, ScanResult& res )
{
	char lb[ 256 ];
	++res.images;
	if( words.empty() )
	{
		snprintf( lb, sizeof( lb ), L( "Bild %d: kein Text erkannt" ), img + 1 );
		res.log += std::string( lb ) + "\n";
		return;
	}
	//1 lines: words with overlapping vertical centres
	std::vector< float > hs;
	for( auto& w : words ) hs.push_back( w.y1 - w.y0 );
	const float mh = std::max( 4.0f, Median( hs ) );
	std::vector< ScanWord > ws = words;
	//tilted photo: words of one recognised line lie on one baseline; their median slope is the tilt. The word
	//boxes are turned back around the middle so that rows are rows again (keystone from below stays as it is)
	{
		std::map< int, std::pair< const ScanWord*, const ScanWord* > > ends;
		for( auto& w : ws )
			if( w.line >= 0 )
			{
				auto& e = ends[ w.line ];
				if( !e.first || w.x0 < e.first->x0 ) e.first = &w;
				if( !e.second || w.x1 > e.second->x1 ) e.second = &w;
			}
		std::vector< float > slopes;
		for( auto& kv : ends )
		{
			const ScanWord *a = kv.second.first, *b = kv.second.second;
			const float dx = ( b->x0 + b->x1 - a->x0 - a->x1 ) * 0.5f;
			if( a != b && dx > mh * 2.5f ) slopes.push_back( ( b->y0 + b->y1 - a->y0 - a->y1 ) * 0.5f / dx );
		}
		const float sl = slopes.size() >= 3 ? Median( slopes ) : 0.0f;
		if( fabsf( sl ) > 0.004f && fabsf( sl ) < 0.35f )
		{
			float cx = 0, cy = 0;
			for( auto& w : ws ) { cx += w.x0 + w.x1; cy += w.y0 + w.y1; }
			cx /= 2.0f * ws.size();
			cy /= 2.0f * ws.size();
			const float an = atanf( sl ), c = cosf( an ), s = sinf( an );
			for( auto& w : ws )
			{
				const float mx = ( w.x0 + w.x1 ) * 0.5f - cx, my = ( w.y0 + w.y1 ) * 0.5f - cy, hw = ( w.x1 - w.x0 ) * 0.5f;
				//the box of a tilted word is taller than the word: height from the box minus the tilt over its width
				const float hh = std::max( ( w.y1 - w.y0 ) * 0.5f - fabsf( s ) * hw, ( w.y1 - w.y0 ) * 0.25f );
				const float rx = cx + mx * c + my * s, ry = cy - mx * s + my * c;
				w.x0 = rx - hw; w.x1 = rx + hw; w.y0 = ry - hh; w.y1 = ry + hh;
			}
			char b2[ 96 ];
			snprintf( b2, sizeof( b2 ), L( "Bild %d: um %.1f° gedreht fotografiert, ausgeglichen" ), img + 1, an / kDeg );
			res.log += std::string( b2 ) + "\n";
		}
	}
	hs.clear();
	for( auto& w : ws ) hs.push_back( w.y1 - w.y0 );
	const float mhd = std::max( 4.0f, Median( hs ) );
	std::sort( ws.begin(), ws.end(), []( const ScanWord& a, const ScanWord& b ) { return a.y0 + a.y1 < b.y0 + b.y1; } );
	std::vector< Line > lines;
	for( auto& w : ws )
	{
		const float yc = ( w.y0 + w.y1 ) * 0.5f;
		if( !lines.empty() && fabsf( yc - lines.back().yc ) < mhd * 0.55f )
		{
			Line& l = lines.back();
			l.w.push_back( w );
			l.yc = ( l.yc * ( l.w.size() - 1 ) + yc ) / l.w.size();
			continue;
		}
		Line l;
		l.w.push_back( w );
		l.yc = yc;
		lines.push_back( l );
	}
	for( auto& l : lines )
	{
		std::sort( l.w.begin(), l.w.end(), []( const ScanWord& a, const ScanWord& b ) { return a.x0 < b.x0; } );
		std::vector< float > h;
		l.y0 = 1e9f;
		l.y1 = -1e9f;
		for( auto& w : l.w ) { h.push_back( w.y1 - w.y0 ); l.y0 = std::min( l.y0, w.y0 ); l.y1 = std::max( l.y1, w.y1 ); }
		l.h = Median( h );
	}
	//cells: words of a line split at wide gaps
	auto cellsOf = [ & ]( const Line& l ) {
		std::vector< Cell > cs;
		for( auto& w : l.w )
		{
			if( !cs.empty() && w.x0 - cs.back().x1 < mh * 1.1f )
			{
				Cell& c = cs.back();
				//a gap inside a number group ("1 ¯041") stays without space so the address parses as one
				const bool tight = w.x0 - c.x1 < mh * 0.25f;
				c.text += tight ? "" : " ";
				c.text += w.text;
				c.x1 = std::max( c.x1, w.x1 );
				continue;
			}
			Cell c;
			c.text = w.text;
			c.x0   = w.x0;
			c.x1   = w.x1;
			cs.push_back( c );
		}
		return cs;
	};
	//2 header: the line(s) with the most column words; multi-line headers ("DMX / Adresse") are merged
	std::vector< Col > cols;
	int headerLine = -1;
	{
		int best = 0;
		for( int i = 0; i < (int)lines.size(); ++i )
		{
			std::set< int > fs;
			int known = 0;
			for( int k = std::max( 0, i - 1 ); k <= std::min( (int)lines.size() - 1, i + 1 ); ++k )
			{
				if( k != i && fabsf( lines[ k ].yc - lines[ i ].yc ) > mh * 2.6f ) continue;
				for( auto& w : lines[ k ].w )
				{
					Field f = HeaderField( w.text );
					if( f != FNone && f != FIgnore ) { fs.insert( f ); ++known; }
				}
			}
			const int score = (int)fs.size() * 10 + known;
			if( fs.size() >= 2 && ( fs.count( FAddr ) || fs.count( FType ) ) && score > best ) { best = score; headerLine = i; }
		}
		if( headerLine >= 0 )
		{
			//words of the header band
			std::vector< ScanWord > hw;
			float hy0 = lines[ headerLine ].y0, hy1 = lines[ headerLine ].y1;
			for( int k = std::max( 0, headerLine - 1 ); k <= std::min( (int)lines.size() - 1, headerLine + 1 ); ++k )
				if( k == headerLine || fabsf( lines[ k ].yc - lines[ headerLine ].yc ) <= mh * 2.6f )
				{
					//a neighbour line belongs to the header only if it has no address / number cells of its own
					bool data = false;
					if( k != headerLine )
						for( auto& c : cellsOf( lines[ k ] ) )
							if( LooksAddress( c.text ) ) data = true;
					if( data ) continue;
					for( auto& w : lines[ k ].w ) hw.push_back( w );
					hy0 = std::min( hy0, lines[ k ].y0 );
					hy1 = std::max( hy1, lines[ k ].y1 );
				}
			std::sort( hw.begin(), hw.end(), []( const ScanWord& a, const ScanWord& b ) { return a.x0 < b.x0; } );
			//column groups: header words that overlap horizontally (stacked lines) or are close
			struct G { float x0, x1; std::vector< Field > f; std::string text; };
			std::vector< G > gs;
			for( auto& w : hw )
			{
				Field f = HeaderField( w.text );
				bool merged = false;
				for( auto& g : gs )
					if( w.x0 < g.x1 + mh * 0.6f && w.x1 > g.x0 - mh * 0.6f )
					{
						g.x0 = std::min( g.x0, w.x0 );
						g.x1 = std::max( g.x1, w.x1 );
						g.f.push_back( f );
						g.text += " " + w.text;
						merged = true;
						break;
					}
				if( !merged ) gs.push_back( { w.x0, w.x1, { f }, w.text } );
			}
			for( auto& g : gs )
			{
				//field of the group: a specific word wins over "dmx" / generic ones
				Field f = FNone;
				for( Field x : g.f )
					if( x != FNone && ( f == FNone || f == FIgnore || ( f == FAddr && x != FIgnore ) ) ) f = x;
				//"DMX Adresse" -> address, "Scheinwerfer Modus" -> mode
				for( Field x : g.f ) if( x == FMode ) f = FMode;
				if( f == FNone ) f = FIgnore;
				cols.push_back( { f, g.x0, g.x1 } );
			}
			//a field used twice (e.g. "Gerät" + "Gerätetyp"): the one nearer to typical order stays, the other is ignored
			std::string fl;
			const char* fn[] = { L( "Nummer" ), L( "Typ" ), L( "Modus" ), L( "Name" ), L( "Adresse" ), "Universe", "-" };
			for( size_t i = 0; i < cols.size(); ++i ) fl += std::string( i ? ", " : "" ) + fn[ cols[ i ].f ];
			snprintf( lb, sizeof( lb ), L( "Bild %d: Kopfzeile erkannt (%s)" ), img + 1, fl.c_str() );
			res.log += std::string( lb ) + "\n";
			lines[ headerLine ].y1 = hy1;
		}
		else
		{
			std::vector< std::vector< Cell > > rowCells;
			for( auto& l : lines ) rowCells.push_back( cellsOf( l ) );
			cols = ColumnsByContent( rowCells, mh );
			std::string fl;
			const char* fn[] = { L( "Nummer" ), L( "Typ" ), L( "Modus" ), L( "Name" ), L( "Adresse" ), "Universe", "-" };
			for( size_t i = 0; i < cols.size(); ++i ) fl += std::string( i ? ", " : "" ) + fn[ cols[ i ].f ];
			snprintf( lb, sizeof( lb ), L( "Bild %d: keine Kopfzeile, Spalten nach Inhalt (%s)" ), img + 1, fl.c_str() );
			res.log += std::string( lb ) + "\n";
		}
	}
	const float headerBottom = headerLine >= 0 ? lines[ headerLine ].y1 : -1e9f;
	std::vector< float > lineHs;
	for( int i = headerLine + 1; i < (int)lines.size(); ++i ) lineHs.push_back( lines[ i ].h );
	const float dataH = std::max( mh, Median( lineHs ) );
	int dropped = 0, taken = 0;
	//3 data rows
	for( int i = std::max( 0, headerLine + 1 ); i < (int)lines.size(); ++i )
	{
		const Line& l = lines[ i ];
		if( l.y0 < headerBottom - mh * 0.2f ) { ++dropped; continue; }//hidden behind the header (scrolled list)
		std::vector< Cell > cs = cellsOf( l );
		if( cs.size() < 2 ) continue;
		ScanRow r;
		r.img = img;
		r.y   = l.yc;
		r.seen.push_back( { img, l.yc } );
		std::string fields[ FCount ];
		if( !cols.empty() )
		{
			for( auto& c : cs )
			{
				//nearest column centre (columns are centred or left aligned, cells may be wider than headers)
				int best   = -1;
				float bd   = 1e9f;
				for( int k = 0; k < (int)cols.size(); ++k )
				{
					const float cc = ( cols[ k ].x0 + cols[ k ].x1 ) * 0.5f;
					float d        = fabsf( c.Xc() - cc );
					if( c.x0 <= cc && c.x1 >= cc ) d *= 0.3f;//the cell covers the header centre
					if( d < bd ) { bd = d; best = k; }
				}
				if( best < 0 ) continue;
				std::string& f = fields[ cols[ best ].f ];
				f += ( f.empty() ? "" : " " ) + c.text;
			}
			//an address in another column (shifted table, header word not recognised): take it if the address column is empty.
			//Only a cell that is nothing but an address, and not the type / name text ("LED Bar 252-10")
			if( fields[ FAddr ].empty() )
				for( auto& c : cs )
				{
					bool pure = true;
					for( char ch : c.text ) pure = pure && ( isdigit( (unsigned char)ch ) || strchr( "-./: OolI|", ch ) || (unsigned char)ch >= 0x80 );
					if( pure && LooksAddress( c.text ) && c.text != fields[ FType ] && c.text != fields[ FName ] && fields[ FType ].find( c.text ) == std::string::npos &&
					    fields[ FName ].find( c.text ) == std::string::npos )
					{
						fields[ FAddr ] = c.text;
						break;
					}
				}
		}
		else
		{
			//by content: number, text (type), mode ("8ch"), text (name), address
			int texts = 0;
			for( size_t k = 0; k < cs.size(); ++k )
			{
				const Cell& c = cs[ k ];
				const std::string cc = Compact( c.text );
				if( LooksAddress( c.text ) && fields[ FAddr ].empty() ) fields[ FAddr ] = c.text;
				else if( k == 0 && IsDigits( Compact( ScanFoldDigits( c.text ) ) ) && cc.size() <= 4 ) fields[ FId ] = c.text;
				else if( ScanParseFootprint( c.text ) > 0 && !IsDigits( cc ) && fields[ FMode ].empty() ) fields[ FMode ] = c.text;
				else if( texts == 0 ) { fields[ FType ] = c.text; ++texts; }
				else if( texts == 1 ) { fields[ FName ] = c.text; ++texts; }
			}
		}
		//id
		{
			std::string s = Compact( ScanFoldDigits( fields[ FId ] ) );
			if( IsDigits( s ) && s.size() <= 5 ) r.id = atoi( s.c_str() );
		}
		r.type     = fields[ FType ];
		r.mode     = fields[ FMode ];
		r.name     = fields[ FName ];
		r.addrText = fields[ FAddr ];
		int u = 0, a = 0;
		if( !r.addrText.empty() && ScanParseAddress( r.addrText, u, a ) ) { r.universe = u; r.address = a; }
		if( !fields[ FUni ].empty() )
		{
			std::string s = Compact( ScanFoldDigits( fields[ FUni ] ) );
			if( IsDigits( s ) ) r.universe = std::max( 1, atoi( s.c_str() ) );
		}
		if( r.address > 0 && r.universe <= 0 ) r.universe = 1;
		r.footprint = ScanParseFootprint( r.mode );
		if( r.type.empty() && !r.name.empty() ) r.type = r.name;
		//keep only lamp rows: a type and an address (or at least a number + type when the address is missing)
		if( r.type.empty() || ( r.address <= 0 && r.id <= 0 ) ) continue;
		if( l.h < dataH * 0.7f ) { ++dropped; continue; }//cut off at the image edge
		r.quality = ( r.id > 0 ) + ( !r.type.empty() ) + ( r.address > 0 ) * 2 + ( !r.mode.empty() ) + ( !r.name.empty() );
		if( r.address <= 0 ) r.warn.push_back( "Adresse nicht lesbar" );
		ScanMergeRow( res, std::move( r ) );
		++taken;
	}
	res.dropped += dropped;
	snprintf( lb, sizeof( lb ), dropped ? L( "Bild %d: %d Zeilen gelesen, %d abgeschnittene ignoriert" ) : L( "Bild %d: %d Zeilen gelesen" ), img + 1, taken, dropped );
	res.log += std::string( lb ) + "\n";
	std::stable_sort( res.rows.begin(), res.rows.end(), []( const ScanRow& a, const ScanRow& b ) {
		if( ( a.id > 0 ) != ( b.id > 0 ) ) return a.id > 0;
		if( a.id != b.id ) return a.id < b.id;
		return a.universe != b.universe ? a.universe < b.universe : a.address < b.address;
	} );
}

void ScanFillIds( ScanResult& res )
{
	//a missing lamp number between numbered rows of the same image (or at the start / end of a run) is the next / previous
	//number; repeated so that two missing numbers in a row are found too
	std::set< int > used;
	for( auto& r : res.rows ) if( r.id > 0 ) used.insert( r.id );
	for( bool changed = true; changed; )
	{
		changed = false;
		for( auto& r : res.rows )
		{
			if( r.id > 0 ) continue;
			//neighbours in the same image (a lamp read in several images counts in each of them)
			const ScanRow *up = nullptr, *dn = nullptr;
			float upY = -1e9f, dnY = 1e9f;
			for( auto& o : res.rows )
			{
				if( &o == &r ) continue;
				for( auto& sg : o.seen )
				{
					if( sg.first != r.img ) continue;
					if( sg.second < r.y && sg.second > upY ) { upY = sg.second; up = &o; }
					if( sg.second > r.y && sg.second < dnY ) { dnY = sg.second; dn = &o; }
				}
			}
			int cand = 0;
			if( up && up->id > 0 && ( !dn || dn->id <= 0 || dn->id == up->id + 2 ) ) cand = up->id + 1;
			else if( dn && dn->id > 1 && ( !up || up->id <= 0 ) ) cand = dn->id - 1;
			if( cand <= 0 || used.count( cand ) ) continue;
			r.id = cand;
			used.insert( cand );
			r.warn.push_back( "Nr. ergänzt (nicht lesbar)" );
			changed = true;
		}
	}
	std::stable_sort( res.rows.begin(), res.rows.end(), []( const ScanRow& a, const ScanRow& b ) {
		if( ( a.id > 0 ) != ( b.id > 0 ) ) return a.id > 0;
		if( a.id != b.id ) return a.id < b.id;
		return a.universe != b.universe ? a.universe < b.universe : a.address < b.address;
	} );
}

void ScanFillFootprints( ScanResult& res )
{
	//per type: the smallest gap from a lamp to the next used address of the same universe
	std::map< std::string, int > gap;
	for( auto& r : res.rows )
	{
		if( r.address <= 0 ) continue;
		int next = 513;
		for( auto& o : res.rows )
			if( &o != &r && o.universe == r.universe && o.address > r.address ) next = std::min( next, o.address );
		if( next > 512 ) continue;
		const std::string k = Compact( r.type ) + "|" + Compact( r.mode );
		auto it             = gap.find( k );
		gap[ k ]            = it == gap.end() ? next - r.address : std::min( it->second, next - r.address );
	}
	for( auto& r : res.rows )
		if( r.footprint <= 0 )
		{
			auto it = gap.find( Compact( r.type ) + "|" + Compact( r.mode ) );
			if( it != gap.end() && it->second >= 1 && it->second <= 64 ) r.footprint = -it->second;//negative = guessed from the gaps (upper limit)
		}
}

//================================================================ channel tokens (AI <-> fixture editor)
static const struct { const char* tok; EdType t; } kTok[] = {
	{ "dimmer", EdType::Dimmer }, { "shutter", EdType::Shutter }, { "strobe", EdType::Strobe }, { "shutterstrobe", EdType::ShutterStrobe },
	{ "red", EdType::Red }, { "green", EdType::Green }, { "blue", EdType::Blue }, { "white", EdType::White }, { "warmwhite", EdType::WarmWhite },
	{ "coldwhite", EdType::ColdWhite }, { "amber", EdType::Amber }, { "uv", EdType::UV }, { "lime", EdType::Lime }, { "cyan", EdType::Cyan },
	{ "magenta", EdType::Magenta }, { "yellow", EdType::Yellow }, { "cto", EdType::CTO }, { "colorwheel", EdType::ColorWheel },
	{ "colormacro", EdType::ColorMacro }, { "pan", EdType::Pan }, { "tilt", EdType::Tilt }, { "pantiltspeed", EdType::PanTiltSpeed },
	{ "zoom", EdType::Zoom }, { "focus", EdType::Focus }, { "iris", EdType::Iris }, { "frost", EdType::Frost }, { "gobo", EdType::GoboWheel },
	{ "goborotation", EdType::GoboRotation }, { "prism", EdType::Prism }, { "prismrotation", EdType::PrismRotation }, { "fog", EdType::Fog },
	{ "fanspeed", EdType::FanSpeed }, { "effect", EdType::Effect }, { "effectspeed", EdType::EffectSpeed }, { "control", EdType::Control },
	{ "nofunction", EdType::NoFunction }, { "generic", EdType::Generic },
};
const std::vector< const char* >& ScanChannelTokens()
{
	static std::vector< const char* > v;
	if( v.empty() )
		for( auto& t : kTok ) v.push_back( t.tok );
	return v;
}
bool ScanTokenToEd( const std::string& tok, EdType& t )
{
	std::string c = Compact( tok );
	if( c == "pantilt" || c == "panfine" || c == "tiltfine" ) return false;
	if( c == "intensity" || c == "master" || c == "masterdimmer" ) c = "dimmer";
	if( c == "colourwheel" ) c = "colorwheel";
	if( c == "colormacros" || c == "colourmacro" || c == "macro" || c == "macros" ) c = "colormacro";
	if( c == "speed" || c == "programspeed" ) c = "effectspeed";
	if( c == "mode" || c == "program" || c == "programs" || c == "auto" || c == "sound" || c == "function" ) c = "control";
	if( c == "ww" ) c = "warmwhite";
	if( c == "cw" ) c = "coldwhite";
	if( c == "ultraviolet" ) c = "uv";
	if( c == "colortemperature" || c == "cct" ) c = "cto";
	for( auto& k : kTok )
		if( c == k.tok ) { t = k.t; return true; }
	return false;
}

//================================================================ suggestions for unknown lamp types
int ScanGuessCategory( const std::string& type )
{
	const std::string c = Compact( type );
	auto has            = [ & ]( const char* w ) { return c.find( w ) != std::string::npos; };
	if( has( "hazer" ) || has( "haze" ) || has( "fog" ) || has( "nebel" ) || has( "smoke" ) ) return 6;
	if( has( "laser" ) ) return 8;
	if( has( "blinder" ) ) return 5;
	if( has( "strobe" ) || has( "atomic" ) ) return 4;
	if( has( "scanner" ) ) return 2;
	if( has( "moving" ) || has( "movinghead" ) || has( "mhx" ) || has( "beam" ) || has( "spot" ) && has( "led" ) == false ) return 1;
	if( has( "bar" ) || has( "leiste" ) || has( "batten" ) || has( "strip" ) || has( "pixel" ) || has( "lcb" ) || has( "tube" ) ) return 3;
	if( has( "fresnel" ) || has( "profile" ) || has( "ellipsoid" ) || has( "dimmer" ) || has( "halogen" ) || has( "par64" ) || has( "pc" ) && c.size() < 6 ) return 7;
	return 0;
}
namespace
{
std::vector< EdType > ColorsOf( const std::string& type )
{
	const std::string c = Compact( type );
	auto has            = [ & ]( const char* w ) { return c.find( w ) != std::string::npos; };
	using E             = EdType;
	if( has( "rgbwauv" ) || has( "rgbwa+uv" ) || has( "6in1" ) ) return { E::Red, E::Green, E::Blue, E::White, E::Amber, E::UV };
	if( has( "rgbwa" ) || has( "rgbaw" ) || has( "5in1" ) ) return { E::Red, E::Green, E::Blue, E::White, E::Amber };
	//"18Q", "QT", "Quad": quad colour LEDs = RGBW
	bool quad = has( "rgbw" ) || has( "qcl" ) || has( "4in1" ) || has( "quad" ) || has( "qt" );
	for( size_t i = 1; i < c.size() && !quad; ++i )
		if( c[ i ] == 'q' && isdigit( (unsigned char)c[ i - 1 ] ) ) quad = true;
	if( quad && !has( "rgba" ) ) return { E::Red, E::Green, E::Blue, E::White };
	if( has( "rgba" ) ) return { E::Red, E::Green, E::Blue, E::Amber };
	if( has( "rgb" ) || has( "tcl" ) || has( "3in1" ) ) return { E::Red, E::Green, E::Blue };
	return {};
}
}//namespace
EdFixture ScanSuggestFixture( const std::string& type, const std::string& modeText, int footprint, const ScanTypeHint* hint )
{
	EdFixture f;
	f.pool.clear();
	f.modes.assign( 1, EdMode() );
	//manufacturer + model: the first word is the manufacturer when there are more words
	std::string t = type;
	while( !t.empty() && t.back() == ' ' ) t.pop_back();
	size_t sp = t.find( ' ' );
	if( hint && !hint->model.empty() )
	{
		f.manufacturer = hint->manufacturer.empty() ? "Patchplan" : hint->manufacturer;
		f.name         = hint->model;
	}
	else if( sp != std::string::npos )
	{
		f.manufacturer = t.substr( 0, sp );
		f.name         = t.substr( sp + 1 );
	}
	else
	{
		f.manufacturer = "Patchplan";
		f.name         = t.empty() ? "Lampe" : t;
	}
	const int fp     = abs( footprint );
	f.category       = ScanGuessCategory( type );
	std::string mn   = modeText;
	if( mn.empty() ) mn = fp > 0 ? std::to_string( fp ) + "ch" : "Standard";
	f.modes[ 0 ].name = mn;
	auto add = [ & ]( EdType e ) {
		std::string base = EdTypeName( e );
		f.pool.push_back( MakeChannel( e, UniqueChannelName( f, base ) ) );
		f.modes[ 0 ].ch.push_back( (int)f.pool.size() - 1 );
	};
	if( hint && ( !hint->channels.empty() || hint->pixels > 0 ) )
	{
		const std::string k = Compact( hint->kind );
		if( k == "movinghead" || k == "moving" ) f.category = 1;
		else if( k == "scanner" ) f.category = 2;
		else if( k == "bar" || k == "pixelbar" ) f.category = 3;
		else if( k == "strobe" ) f.category = 4;
		else if( k == "blinder" ) f.category = 5;
		else if( k == "hazer" || k == "fog" ) f.category = 6;
		else if( k == "dimmer" || k == "fresnel" || k == "profile" ) f.category = 7;
		else if( k == "laser" ) f.category = 8;
		else if( k == "par" || k == "wash" ) f.category = 0;
		for( auto& c : hint->channels )
		{
			EdType e;
			add( ScanTokenToEd( c, e ) ? e : EdType::Generic );
		}
		if( hint->pixels > 0 )
		{
			f.pixels = hint->pixels;
			for( auto& c : hint->pixelChannels )
			{
				EdType e;
				if( ScanTokenToEd( c, e ) ) f.pixelChannels.push_back( e );
			}
			if( f.pixelChannels.empty() ) f.pixelChannels = { EdType::Red, EdType::Green, EdType::Blue };
		}
		if( hint->beam > 0 ) f.beamMin = f.beamMax = hint->beam;
	}
	else
	{
		using E                = EdType;
		std::vector< E > cols  = ColorsOf( type );
		const bool white       = cols.empty() && ( f.category == 7 || f.category == 5 || f.category == 4 || fp == 1 || fp == 2 );
		if( cols.empty() && !white ) cols = { E::Red, E::Green, E::Blue };
		const int nc = (int)cols.size();
		if( fp <= 0 )
		{
			if( white ) add( E::Dimmer );
			else for( E e : cols ) add( e );
		}
		else if( f.category == 6 )
		{
			add( E::Fog );
			if( fp >= 2 ) add( E::FanSpeed );
			for( int i = 2; i < fp; ++i ) add( E::Generic );
		}
		else if( white )
		{
			add( E::Dimmer );
			if( fp >= 2 ) add( E::Strobe );
			for( int i = 2; i < fp; ++i ) add( E::Generic );
		}
		else if( f.category == 3 && fp >= 12 && fp % nc == 0 && fp / nc >= 4 )
		{
			f.pixels        = fp / nc;
			f.pixelChannels = cols;
		}
		else if( f.category != 3 && fp >= 12 && fp % 3 == 0 && nc == 3 )
		{
			f.category      = 3;
			f.pixels        = fp / 3;
			f.pixelChannels = cols;
		}
		else if( fp == nc ) for( E e : cols ) add( e );
		else if( fp == nc + 1 ) { add( E::Dimmer ); for( E e : cols ) add( e ); }
		else if( fp == nc + 2 ) { add( E::Dimmer ); for( E e : cols ) add( e ); add( E::Strobe ); }
		else if( fp < nc ) { for( int i = 0; i < fp; ++i ) add( cols[ i ] ); }
		else
		{
			add( E::Dimmer );
			for( E e : cols ) add( e );
			add( E::Strobe );
			while( f.Footprint( 0 ) < fp ) add( E::Generic );
		}
	}
	f.modes[ 0 ].pixels = f.pixels > 0;
	//body + optics by category
	switch( f.category )
	{
	case 1: f.dimsMm = V3( 340, 450, 300 ); f.beamMin = f.beamMax = hint && hint->beam > 0 ? hint->beam : 15; f.lumens = 8000; break;
	case 3: f.dimsMm = V3( 1000, 90, 80 ); if( !( hint && hint->beam > 0 ) ) f.beamMin = f.beamMax = 30; f.lumens = 1500; break;
	case 4: f.dimsMm = V3( 400, 200, 150 ); f.beamMin = f.beamMax = 90; f.lumens = 10000; break;
	case 5: f.dimsMm = V3( 400, 400, 200 ); f.beamMin = f.beamMax = 60; f.lumens = 6000; f.kelvin = 3000; break;
	case 6: f.dimsMm = V3( 450, 300, 300 ); break;
	case 7: f.dimsMm = V3( 280, 300, 330 ); if( !( hint && hint->beam > 0 ) ) f.beamMin = f.beamMax = 30; f.lumens = 5000; f.kelvin = 3200; break;
	default: f.dimsMm = V3( 260, 300, 220 ); if( !( hint && hint->beam > 0 ) ) f.beamMin = f.beamMax = 25; f.lumens = 3500; break;
	}
	return f;
}
std::string ScanEdSummary( const EdFixture& f )
{
	std::string s;
	if( f.modes.empty() ) return s;
	for( int i : f.modes[ 0 ].ch )
		if( i >= 0 && i < (int)f.pool.size() ) s += ( s.empty() ? "" : ", " ) + f.pool[ i ].name;
	if( f.pixels > 0 && f.modes[ 0 ].pixels )
	{
		std::string p;
		for( EdType t : f.pixelChannels ) p += ( p.empty() ? "" : " " ) + std::string( EdTypeName( t ) );
		s += ( s.empty() ? "" : ", " ) + std::to_string( f.pixels ) + " x (" + p + ")";
	}
	return s;
}

//================================================================ matching
std::vector< ScanCand > ScanFindTypes( const Library& lib, const std::string& type, const std::string& modeText, int footprint, int max )
{
	std::vector< ScanCand > out;
	if( Compact( type ).size() < 2 ) return out;
	const int fp = abs( footprint );
	for( auto& up : lib.defs )
	{
		const FixtureDef& d = *up;
		if( d.modes.empty() ) continue;
		float s = std::max( ScanSimilarity( type, d.manufacturer + " " + d.name ), ScanSimilarity( type, d.name ) * 0.97f );
		if( !d.shortName.empty() ) s = std::max( s, ScanSimilarity( type, d.shortName ) * 0.95f );
		if( s < 0.45f ) continue;
		//mode: same name, else same channel count (a guessed count from the gaps is an upper limit)
		int mode = -1;
		const std::string mc = Compact( modeText );
		for( int m = 0; m < (int)d.modes.size() && !mc.empty(); ++m )
			if( Compact( d.modes[ m ].name ) == mc || Compact( d.modes[ m ].shortName ) == mc ) mode = m;
		if( mode < 0 && fp > 0 )
			for( int m = 0; m < (int)d.modes.size(); ++m )
				if( footprint > 0 ? d.modes[ m ].Footprint() == fp : d.modes[ m ].Footprint() <= fp ) { if( mode < 0 || d.modes[ m ].Footprint() > d.modes[ mode ].Footprint() ) mode = m; }
		if( mode < 0 && fp > 0 ) s -= 0.2f;//no mode with this many channels
		if( mode < 0 ) mode = 0;
		out.push_back( { &d, mode, Saturate( s ) } );
	}
	std::stable_sort( out.begin(), out.end(), []( const ScanCand& a, const ScanCand& b ) { return a.score > b.score; } );
	if( (int)out.size() > max ) out.resize( max );
	return out;
}
std::vector< ScanGroup > ScanGroupRows( const ScanResult& res, const Library& lib )
{
	std::vector< ScanGroup > gs;
	for( int i = 0; i < (int)res.rows.size(); ++i )
	{
		const ScanRow& r = res.rows[ i ];
		ScanGroup* g     = nullptr;
		for( auto& x : gs )
			if( ( Compact( x.type ) == Compact( r.type ) || ScanSimilarity( x.type, r.type ) > 0.9f ) && Compact( x.modeText ) == Compact( r.mode ) ) g = &x;
		if( !g )
		{
			gs.push_back( ScanGroup() );
			g           = &gs.back();
			g->type     = r.type;
			g->modeText = r.mode;
		}
		g->rows.push_back( i );
		if( r.footprint > 0 ) g->footprint = r.footprint;
		else if( r.footprint < 0 && g->footprint <= 0 ) g->footprint = g->footprint == 0 ? r.footprint : std::max( g->footprint, r.footprint );
	}
	for( auto& g : gs )
	{
		g.cands = ScanFindTypes( lib, g.type, g.modeText, g.footprint, 8 );
		const ScanTypeHint* hint = nullptr;
		for( auto& h : res.hints )
			if( Compact( h.type ) == Compact( g.type ) || ScanSimilarity( h.type, g.type ) > 0.9f ) hint = &h;
		if( hint && g.footprint <= 0 && hint->footprint > 0 ) g.footprint = hint->footprint;
		//a confident library hit with a fitting mode is taken; else a new lamp type is proposed
		const bool modeOk = !g.cands.empty() && ( g.footprint == 0 || ( g.footprint > 0 ? g.cands[ 0 ].def->modes[ g.cands[ 0 ].mode ].Footprint() == g.footprint : g.cands[ 0 ].def->modes[ g.cands[ 0 ].mode ].Footprint() <= -g.footprint ) );
		//clear winner: very similar, or similar with exactly this channel count and well ahead of the next one
		const float second = g.cands.size() > 1 ? g.cands[ 1 ].score : 0.0f;
		const bool exactFp = !g.cands.empty() && g.footprint > 0 && g.cands[ 0 ].def->modes[ g.cands[ 0 ].mode ].Footprint() == g.footprint;
		if( !g.cands.empty() && modeOk && ( g.cands[ 0 ].score >= 0.86f || ( exactFp && g.cands[ 0 ].score >= 0.75f && g.cands[ 0 ].score - second >= 0.12f ) ) )
		{
			g.pick = 0;
			g.mode = g.cands[ 0 ].mode;
		}
		g.ed       = ScanSuggestFixture( g.type, g.modeText, g.footprint, hint );
		g.fromHint = hint != nullptr;
		g.edSource = hint ? "KI" : "Vorschlag";//shown through Ls()
	}
	return gs;
}

//================================================================ Claude API
namespace
{
std::string B64( const uint8_t* p, size_t n )
{
	static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string o;
	o.reserve( ( n + 2 ) / 3 * 4 );
	for( size_t i = 0; i < n; i += 3 )
	{
		uint32_t v = (uint32_t)p[ i ] << 16 | ( i + 1 < n ? (uint32_t)p[ i + 1 ] << 8 : 0 ) | ( i + 2 < n ? p[ i + 2 ] : 0 );
		o += t[ v >> 18 & 63 ];
		o += t[ v >> 12 & 63 ];
		o += i + 1 < n ? t[ v >> 6 & 63 ] : '=';
		o += i + 2 < n ? t[ v & 63 ] : '=';
	}
	return o;
}
void JpgSink( void* ctx, void* data, int size ) { auto* v = (std::vector< uint8_t >*)ctx; v->insert( v->end(), (uint8_t*)data, (uint8_t*)data + size ); }
//JPEG for the API: long side at most 2000 px (box filter), quality 88
std::string ImageB64( const ScanImage& im )
{
	int w = im.w, h = im.h;
	const int lim = 2000;
	std::vector< uint8_t > rgb;
	if( std::max( w, h ) > lim )
	{
		const float s = (float)lim / std::max( w, h );
		const int nw = std::max( 1, (int)( w * s ) ), nh = std::max( 1, (int)( h * s ) );
		rgb.resize( (size_t)nw * nh * 3 );
		for( int y = 0; y < nh; ++y )
			for( int x = 0; x < nw; ++x )
			{
				const int x0 = x * w / nw, x1 = std::max( x0 + 1, ( x + 1 ) * w / nw ), y0 = y * h / nh, y1 = std::max( y0 + 1, ( y + 1 ) * h / nh );
				uint32_t acc[ 3 ] = {}, n = 0;
				for( int yy = y0; yy < y1; ++yy )
					for( int xx = x0; xx < x1; ++xx, ++n )
						for( int c = 0; c < 3; ++c ) acc[ c ] += im.rgba[ ( (size_t)yy * w + xx ) * 4 + c ];
				for( int c = 0; c < 3; ++c ) rgb[ ( (size_t)y * nw + x ) * 3 + c ] = (uint8_t)( acc[ c ] / std::max( 1u, n ) );
			}
		w = nw;
		h = nh;
	}
	else
	{
		rgb.resize( (size_t)w * h * 3 );
		for( size_t i = 0; i < (size_t)w * h; ++i )
			for( int c = 0; c < 3; ++c ) rgb[ i * 3 + c ] = im.rgba[ i * 4 + c ];
	}
	std::vector< uint8_t > jpg;
	stbi_write_jpg_to_func( JpgSink, &jpg, w, h, 3, rgb.data(), 88 );
	return B64( jpg.data(), jpg.size() );
}
std::string TokenList()
{
	std::string s;
	for( auto* t : ScanChannelTokens() ) s += std::string( s.empty() ? "" : ", " ) + t;
	return s;
}
const char* kAiRules =
	"Channel tokens (use only these): %TOKENS%.\n"
	"For every lamp type give \"channels\" = the DMX channel order of the mode used in the plan, one token per channel, "
	"so the list length equals the channel count. Use \"pixels\" (number of identical pixel cells) + \"pixelChannels\" "
	"(tokens of one cell, e.g. [\"red\",\"green\",\"blue\"]) for pixel bars; then \"channels\" holds only the channels before the pixel cells. "
	"Use your knowledge of the real product and its manual. If you are not sure about a channel use \"generic\" and say so in \"note\". "
	"\"kind\" is one of: par, bar, movinghead, scanner, strobe, blinder, hazer, dimmer, laser, effect. \"beam\" = beam angle in degrees (0 if unknown).\n";
//one HTTPS POST; returns the body (also on HTTP errors), false + err on transport errors
bool HttpsPost( const std::string& host, const std::string& path, const std::vector< std::pair< std::string, std::string > >& headers, const std::string& body, int timeoutSec, std::string& out, int& status, std::string* err )
{
	out.clear();
	status = 0;
#ifdef _WIN32
	HINTERNET s = WinHttpOpen( L"LightStage", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 );
	if( !s ) s = WinHttpOpen( L"LightStage", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 );
	if( !s ) { if( err ) *err = "WinHttpOpen failed"; return false; }
	const int ms = timeoutSec * 1000;
	WinHttpSetTimeouts( s, 15000, 15000, ms, ms );
	HINTERNET c = WinHttpConnect( s, Widen( host ).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0 );
	HINTERNET r = c ? WinHttpOpenRequest( c, L"POST", Widen( path ).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE ) : nullptr;
	bool ok     = false;
	if( r )
	{
		std::wstring hs;
		for( auto& h : headers ) hs += Widen( h.first + ": " + h.second + "\r\n" );
		ok = WinHttpSendRequest( r, hs.c_str(), (DWORD)-1L, (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0 ) && WinHttpReceiveResponse( r, nullptr );
		if( ok )
		{
			DWORD code = 0, len = sizeof( code );
			WinHttpQueryHeaders( r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX );
			status = (int)code;
			for( ;; )
			{
				DWORD avail = 0;
				if( !WinHttpQueryDataAvailable( r, &avail ) || !avail ) break;
				std::string buf( avail, '\0' );
				DWORD got = 0;
				if( !WinHttpReadData( r, &buf[ 0 ], avail, &got ) || !got ) break;
				out.append( buf.data(), got );
			}
		}
		else if( err )
		{
			char b[ 96 ];
			snprintf( b, sizeof( b ), L( "Verbindung fehlgeschlagen (WinHTTP %lu)" ), (unsigned long)GetLastError() );
			*err = b;
		}
		WinHttpCloseHandle( r );
	}
	else if( err ) *err = "WinHttpOpenRequest failed";
	if( c ) WinHttpCloseHandle( c );
	WinHttpCloseHandle( s );
	return ok;
#else
	//curl from the system: the body goes through a temporary file (images are large)
	char tmpl[] = "/tmp/lightstage_scan_XXXXXX";
	int fd      = mkstemp( tmpl );
	if( fd < 0 ) { if( err ) *err = "no temporary file"; return false; }
	FILE* f = fdopen( fd, "wb" );
	fwrite( body.data(), 1, body.size(), f );
	fclose( f );
	std::string cmd = "curl -sS -m " + std::to_string( timeoutSec ) + " -w '\\n%{http_code}' -X POST 'https://" + host + path + "'";
	for( auto& h : headers ) cmd += " -H '" + h.first + ": " + h.second + "'";
	cmd += " --data-binary @" + std::string( tmpl ) + " 2>&1";
	FILE* p = popen( cmd.c_str(), "r" );
	if( !p ) { remove( tmpl ); if( err ) *err = "curl not found"; return false; }
	char buf[ 4096 ];
	size_t n;
	while( ( n = fread( buf, 1, sizeof( buf ), p ) ) > 0 ) out.append( buf, n );
	const int rc = pclose( p );
	remove( tmpl );
	size_t nl = out.find_last_of( '\n' );
	if( nl != std::string::npos ) { status = atoi( out.c_str() + nl + 1 ); out.resize( nl ); }
	if( rc != 0 && status == 0 ) { if( err ) *err = "curl: " + out; return false; }
	return true;
#endif
}
bool ClaudeCall( const Json& content, const ScanAiCfg& cfg, std::string& text, std::string* err )
{
	if( cfg.key.empty() ) { if( err ) *err = L( "Kein API-Key eingetragen" ); return false; }
	Json req = Json::Obj();
	req.Set( "model", cfg.model.empty() ? std::string( "claude-sonnet-5-5" ) : cfg.model );
	req.Set( "max_tokens", 16000 );
	Json msgs = Json::Arr(), m = Json::Obj();
	m.Set( "role", "user" );
	m.Set( "content", content );
	msgs.Push( m );
	req.Set( "messages", msgs );
	std::string out, terr;
	int status = 0;
	if( !HttpsPost( "api.anthropic.com", "/v1/messages", { { "x-api-key", cfg.key }, { "anthropic-version", "2023-06-01" }, { "content-type", "application/json" } }, WriteJson( req, false ), cfg.timeoutSec, out, status, &terr ) )
	{
		if( err ) *err = terr;
		return false;
	}
	Json j;
	if( !ParseJson( out, j, nullptr ) )
	{
		if( err ) *err = "HTTP " + std::to_string( status ) + ": " + out.substr( 0, 300 );
		return false;
	}
	if( status != 200 || j[ "type" ].Str() == "error" )
	{
		if( err ) *err = "HTTP " + std::to_string( status ) + ": " + j[ "error" ][ "message" ].Str( out.substr( 0, 300 ) );
		return false;
	}
	text.clear();
	for( auto& c : j[ "content" ].a )
		if( c[ "type" ].Str() == "text" ) text += c[ "text" ].Str();
	if( j[ "stop_reason" ].Str() == "max_tokens" && err ) *err = L( "Antwort der KI abgeschnitten (zu viele Lampen in einem Durchgang)" );
	return !text.empty();
}
ScanTypeHint HintOf( const Json& t )
{
	ScanTypeHint h;
	h.type         = t[ "type" ].Str();
	h.manufacturer = t[ "manufacturer" ].Str();
	h.model        = t[ "model" ].Str();
	h.kind         = t[ "kind" ].Str();
	h.footprint    = t[ "footprint" ].I( 0 );
	h.pixels       = t[ "pixels" ].I( 0 );
	h.beam         = t[ "beam" ].F( 0 );
	h.note         = t[ "note" ].Str();
	for( auto& c : t[ "channels" ].a ) h.channels.push_back( c.Str() );
	for( auto& c : t[ "pixelChannels" ].a ) h.pixelChannels.push_back( c.Str() );
	if( h.footprint <= 0 ) h.footprint = (int)h.channels.size() + h.pixels * (int)h.pixelChannels.size();
	return h;
}
bool JsonIn( const std::string& text, Json& j, std::string* err )
{
	const size_t a = text.find( '{' ), b = text.rfind( '}' );
	if( a == std::string::npos || b == std::string::npos || b < a ) { if( err ) *err = L( "Die KI hat kein JSON geliefert" ); return false; }
	return ParseJson( text.substr( a, b - a + 1 ), j, err );
}
}//namespace

bool ScanAiParse( const std::string& text, ScanResult& res, std::string* err )
{
	Json j;
	if( !JsonIn( text, j, err ) ) return false;
	for( auto& o : j[ "rows" ].a )
	{
		ScanRow r;
		r.id       = o[ "id" ].I( 0 );
		r.type     = o[ "type" ].Str();
		r.mode     = o[ "mode" ].Str();
		r.name     = o[ "name" ].Str();
		r.universe = o[ "universe" ].I( 0 );
		r.address  = o[ "address" ].I( 0 );
		r.img      = std::max( 0, o[ "image" ].I( 1 ) - 1 );
		r.addrText = r.address > 0 ? std::to_string( std::max( 1, r.universe ) ) + "-" + std::to_string( r.address ) : "";
		r.footprint = o[ "channels" ].I( 0 );
		if( r.footprint <= 0 ) r.footprint = ScanParseFootprint( r.mode );
		if( r.address > 512 ) { r.universe = ( r.address - 1 ) / 512 + 1; r.address = ( r.address - 1 ) % 512 + 1; }
		if( r.address > 0 && r.universe <= 0 ) r.universe = 1;
		if( r.type.empty() ) continue;
		r.quality = 6;
		if( r.address <= 0 ) r.warn.push_back( "Adresse nicht lesbar" );
		ScanMergeRow( res, std::move( r ) );
	}
	for( auto& t : j[ "types" ].a ) res.hints.push_back( HintOf( t ) );
	if( !j[ "notes" ].Str().empty() ) res.log += L( "KI-Hinweis: " ) + j[ "notes" ].Str() + "\n";
	std::stable_sort( res.rows.begin(), res.rows.end(), []( const ScanRow& a, const ScanRow& b ) {
		if( ( a.id > 0 ) != ( b.id > 0 ) ) return a.id > 0;
		if( a.id != b.id ) return a.id < b.id;
		return a.universe != b.universe ? a.universe < b.universe : a.address < b.address;
	} );
	return true;
}

bool ScanAiImages( const std::vector< const ScanImage* >& imgs, const ScanAiCfg& cfg, ScanResult& res, std::string* err )
{
	Json content = Json::Arr();
	for( auto* im : imgs )
	{
		Json src = Json::Obj();
		src.Set( "type", "base64" );
		src.Set( "media_type", "image/jpeg" );
		src.Set( "data", ImageB64( *im ) );
		Json c = Json::Obj();
		c.Set( "type", "image" );
		c.Set( "source", src );
		content.Push( c );
	}
	std::string rules = kAiRules;
	rules.replace( rules.find( "%TOKENS%" ), 8, TokenList() );
	std::string prompt =
		"The images show a DMX patch plan (patch list) of a venue: screenshots of a lighting console, photos of a screen or of paper, "
		"possibly hand-written. Several images can be parts of the same list (scrolled); the same lamp can appear in more than one image - list it once.\n"
		"Read every lamp row exactly as written. Do not invent rows, do not skip rows. Ignore rows that are cut off at an image edge "
		"unless they are fully readable in another image. Addresses like \"1-051\", \"1.051\" or \"1/51\" mean universe 1, address 51; "
		"a plain number above 512 is an absolute address. Keep the type text as written (manufacturer + model), fix only obvious OCR-like misreadings.\n"
		"Answer with JSON only, no prose:\n"
		"{\"rows\":[{\"id\":1,\"type\":\"Manufacturer Model\",\"mode\":\"8ch\",\"name\":\"...\",\"universe\":1,\"address\":51,\"channels\":8,\"image\":1}],\n"
		" \"types\":[{\"type\":\"same text as in rows\",\"manufacturer\":\"...\",\"model\":\"...\",\"kind\":\"par\",\"footprint\":8,"
		"\"channels\":[\"dimmer\",\"red\",\"green\",\"blue\",\"strobe\",\"colormacro\",\"control\",\"control\"],\"pixels\":0,\"pixelChannels\":[],\"beam\":60,\"note\":\"\"}],\n"
		" \"notes\":\"anything unclear\"}\n"
		"\"id\" = lamp number of the plan (0 if there is none). \"channels\" in rows = channel count of the mode (0 if unknown).\n";
	prompt += rules;
	Json t = Json::Obj();
	t.Set( "type", "text" );
	t.Set( "text", prompt );
	content.Push( t );
	std::string text;
	if( !ClaudeCall( content, cfg, text, err ) ) return false;
	res.engine = "ai";
	res.images = (int)imgs.size();
	if( !ScanAiParse( text, res, err ) ) return false;
	char b[ 96 ];
	snprintf( b, sizeof( b ), L( "KI: %d Lampen, %d Lampentypen gelesen" ), (int)res.rows.size(), (int)res.hints.size() );
	res.log += std::string( b ) + "\n";
	return true;
}

bool ScanAiLayouts( const std::vector< ScanTypeHint >& ask, const ScanAiCfg& cfg, std::vector< ScanTypeHint >& out, std::string* err )
{
	std::string list;
	for( auto& a : ask )
		list += "- type \"" + a.type + "\", mode \"" + a.model + "\", channel count " + ( a.footprint > 0 ? std::to_string( a.footprint ) : std::string( "unknown" ) ) + "\n";
	std::string rules = kAiRules;
	rules.replace( rules.find( "%TOKENS%" ), 8, TokenList() );
	std::string prompt = "These lamp types appear in a DMX patch plan (type as written, mode as written, channel count):\n" + list +
	                     "For each one give the DMX channel layout of that mode. Answer with JSON only:\n"
	                     "{\"types\":[{\"type\":\"same text as given\",\"manufacturer\":\"...\",\"model\":\"...\",\"kind\":\"par\",\"footprint\":8,\"channels\":[...],\"pixels\":0,\"pixelChannels\":[],\"beam\":0,\"note\":\"\"}]}\n" +
	                     rules;
	Json content = Json::Arr(), t = Json::Obj();
	t.Set( "type", "text" );
	t.Set( "text", prompt );
	content.Push( t );
	std::string text;
	if( !ClaudeCall( content, cfg, text, err ) ) return false;
	Json j;
	if( !JsonIn( text, j, err ) ) return false;
	for( auto& o : j[ "types" ].a ) out.push_back( HintOf( o ) );
	return !out.empty();
}

#ifndef _WIN32
bool ScanOcrAvailable() { return false; }
bool ScanOcrImage( const ScanImage&, std::vector< ScanWord >&, std::string* err )
{
	if( err ) *err = L( "Texterkennung ohne KI gibt es nur unter Windows" );
	return false;
}
#endif
}//namespace ls

namespace ls
{
//command line test: LightStage.exe --patchscan "a.png;b.png" report.txt (Windows text recognition, library next to the exe)
int ScanCli( const std::string& images, const std::string& outPath )
{
	Library lib;
	lib.LoadAll( ExeDir() + "\\library" );
	ScanResult res;
	res.engine = "ocr";
	std::string rep;
	size_t a = 0;
	int img  = 0;
	while( a <= images.size() )
	{
		size_t b = images.find( ';', a );
		if( b == std::string::npos ) b = images.size();
		const std::string p = images.substr( a, b - a );
		a = b + 1;
		if( p.empty() ) continue;
		ScanImage im;
		std::vector< ScanWord > ws;
		std::string err;
		const double t0 = Now();
		if( !ScanLoadImage( p, im ) ) rep += "ERR load " + p + ": " + im.err + "\n";
		else if( !ScanOcrImage( im, ws, &err ) ) rep += "ERR ocr " + p + ": " + err + "\n";
		char b2[ 160 ];
		snprintf( b2, sizeof( b2 ), "image %d %s %dx%d words %d (%.2f s)\n", img + 1, FileName( p ).c_str(), im.w, im.h, (int)ws.size(), Now() - t0 );
		rep += b2;
		ScanParseWords( ws, img, res );
		++img;
	}
	ScanFillIds( res );
	ScanFillFootprints( res );
	rep += res.log;
	for( auto& r : res.rows )
	{
		char b[ 512 ];
		snprintf( b, sizeof( b ), "ROW %d | %s | %s | %s | %d-%03d | fp %d | img %d%s\n", r.id, r.type.c_str(), r.mode.c_str(), r.name.c_str(), r.universe, r.address, r.footprint, r.img + 1,
		          r.warn.empty() ? "" : ( " | " + r.warn[ 0 ] ).c_str() );
		rep += b;
	}
	for( auto& g : ScanGroupRows( res, lib ) )
	{
		char b[ 512 ];
		snprintf( b, sizeof( b ), "GROUP %s | %s | fp %d | %d lamps | pick %s (%.2f) | new: %s / %s [%s]\n", g.type.c_str(), g.modeText.c_str(), g.footprint, (int)g.rows.size(),
		          g.pick >= 0 ? ( g.cands[ g.pick ].def->id + " mode " + g.cands[ g.pick ].def->modes[ g.mode ].name ).c_str() : "-", g.Score(), g.ed.manufacturer.c_str(), g.ed.name.c_str(),
		          ScanEdSummary( g.ed ).c_str() );
		rep += b;
		for( size_t k = 0; k < g.cands.size() && k < 3; ++k )
		{
			snprintf( b, sizeof( b ), "   cand %s %.2f\n", g.cands[ k ].def->id.c_str(), g.cands[ k ].score );
			rep += b;
		}
	}
	WriteText( outPath, rep );
	return 0;
}
}//namespace ls
