// patch list from a file (see patchfile.h): MVR reader (scene tree, addresses, places, GDTF lamp types) and
// CSV / text table reader (encoding, delimiter, header, column guess)
#include "patchfile.h"
#include "common.h"
#include "xmlzip.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#ifdef _WIN32
#include <windows.h>
#else
#include "platform/win32_compat.h"
#endif

namespace ls
{
namespace
{
std::string Trim( const std::string& s )
{
	size_t a = 0, b = s.size();
	while( a < b && isspace( (unsigned char)s[ a ] ) ) ++a;
	while( b > a && isspace( (unsigned char)s[ b - 1 ] ) ) --b;
	return s.substr( a, b - a );
}
//lower case letters and digits only, German umlauts folded (UTF-8)
std::string Key( const std::string& s )
{
	std::string t;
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
//first whole number in a text ("Ch 12" -> 12), -1 = none
int FirstInt( const std::string& s )
{
	for( size_t i = 0; i < s.size(); ++i )
		if( isdigit( (unsigned char)s[ i ] ) ) return atoi( s.c_str() + i );
	return -1;
}
bool AllDigits( const std::string& s ) { return !s.empty() && std::all_of( s.begin(), s.end(), []( char c ) { return isdigit( (unsigned char)c ) != 0; } ); }
void Utf8Add( std::string& o, unsigned cp )
{
	if( cp < 0x80 ) o += (char)cp;
	else if( cp < 0x800 ) { o += (char)( 0xC0 | ( cp >> 6 ) ); o += (char)( 0x80 | ( cp & 0x3F ) ); }
	else if( cp < 0x10000 ) { o += (char)( 0xE0 | ( cp >> 12 ) ); o += (char)( 0x80 | ( ( cp >> 6 ) & 0x3F ) ); o += (char)( 0x80 | ( cp & 0x3F ) ); }
	else { o += (char)( 0xF0 | ( cp >> 18 ) ); o += (char)( 0x80 | ( ( cp >> 12 ) & 0x3F ) ); o += (char)( 0x80 | ( ( cp >> 6 ) & 0x3F ) ); o += (char)( 0x80 | ( cp & 0x3F ) ); }
}
bool ValidUtf8( const std::string& s )
{
	for( size_t i = 0; i < s.size(); )
	{
		const unsigned char c = (unsigned char)s[ i ];
		int n = c < 0x80 ? 0 : ( c & 0xE0 ) == 0xC0 ? 1 : ( c & 0xF0 ) == 0xE0 ? 2 : ( c & 0xF8 ) == 0xF0 ? 3 : -1;
		if( n < 0 || i + n >= s.size() ) return false;
		for( int k = 1; k <= n; ++k )
			if( ( (unsigned char)s[ i + k ] & 0xC0 ) != 0x80 ) return false;
		i += n + 1;
	}
	return true;
}

//---------------------------------------------------------------- MVR matrices
struct Mat
{
	float r[ 3 ][ 3 ] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };//column vectors: world = r * local + o
	float o[ 3 ]      = { 0, 0, 0 };
};
Mat MatMul( const Mat& a, const Mat& b )
{
	Mat m;
	for( int i = 0; i < 3; ++i )
	{
		for( int j = 0; j < 3; ++j )
		{
			m.r[ i ][ j ] = 0;
			for( int k = 0; k < 3; ++k ) m.r[ i ][ j ] += a.r[ i ][ k ] * b.r[ k ][ j ];
		}
		m.o[ i ] = a.o[ i ];
		for( int k = 0; k < 3; ++k ) m.o[ i ] += a.r[ i ][ k ] * b.o[ k ];
	}
	return m;
}
//"{ux,uy,uz}{vx,vy,vz}{wx,wy,wz}{ox,oy,oz}": u, v, w = images of the x, y, z axis, o = origin in mm
bool ParseMat( const std::string& s, Mat& m )
{
	float v[ 12 ];
	int n = 0;
	const char* p = s.c_str();
	while( *p && n < 12 )
	{
		if( isdigit( (unsigned char)*p ) || ( ( *p == '-' || *p == '+' || *p == '.' ) && ( isdigit( (unsigned char)p[ 1 ] ) || p[ 1 ] == '.' ) ) )
		{
			char* e  = nullptr;
			v[ n++ ] = (float)strtod( p, &e );
			if( e == p ) break;
			p = e;
		}
		else
			++p;
	}
	if( n < 12 ) return false;
	for( int c = 0; c < 3; ++c )
		for( int r = 0; r < 3; ++r ) m.r[ r ][ c ] = v[ c * 3 + r ];
	for( int r = 0; r < 3; ++r ) m.o[ r ] = v[ 9 + r ];
	return true;
}
float Wrap180( float d )
{
	while( d > 180.0f ) d -= 360.0f;
	while( d <= -180.0f ) d += 360.0f;
	return fabsf( d ) < 0.005f ? 0.0f : d;
}
//MVR room (mm, x right, y to the back of the stage, z up) -> LightStage (m, x right, y up, z to the audience).
//A lamp without rotation hangs in MVR / GDTF (beam down, -z); in LightStage it stands (beam up, +y) -> half a turn about x.
void MatToLs( const Mat& m, V3& pos, V3& rot )
{
	pos = V3( m.o[ 0 ] * 0.001f, m.o[ 2 ] * 0.001f, -m.o[ 1 ] * 0.001f );
	//axes without scale
	float a[ 3 ][ 3 ];
	for( int c = 0; c < 3; ++c )
	{
		const float l = sqrtf( m.r[ 0 ][ c ] * m.r[ 0 ][ c ] + m.r[ 1 ][ c ] * m.r[ 1 ][ c ] + m.r[ 2 ][ c ] * m.r[ 2 ][ c ] );
		for( int r = 0; r < 3; ++r ) a[ r ][ c ] = l > 1e-9f ? m.r[ r ][ c ] / l : ( r == c ? 1.0f : 0.0f );
	}
	//R = C * a * C^T * Rx(180), C: (x,y,z) -> (x,z,-y)
	static const float C[ 3 ][ 3 ] = { { 1, 0, 0 }, { 0, 0, 1 }, { 0, -1, 0 } };
	static const float F[ 3 ][ 3 ] = { { 1, 0, 0 }, { 0, -1, 0 }, { 0, 0, -1 } };
	float t[ 3 ][ 3 ], u[ 3 ][ 3 ], R[ 3 ][ 3 ];
	for( int i = 0; i < 3; ++i )
		for( int j = 0; j < 3; ++j )
		{
			t[ i ][ j ] = 0;
			for( int k = 0; k < 3; ++k ) t[ i ][ j ] += C[ i ][ k ] * a[ k ][ j ];
		}
	for( int i = 0; i < 3; ++i )
		for( int j = 0; j < 3; ++j )
		{
			u[ i ][ j ] = 0;
			for( int k = 0; k < 3; ++k ) u[ i ][ j ] += t[ i ][ k ] * C[ j ][ k ];//* C^T
		}
	for( int i = 0; i < 3; ++i )
		for( int j = 0; j < 3; ++j )
		{
			R[ i ][ j ] = 0;
			for( int k = 0; k < 3; ++k ) R[ i ][ j ] += u[ i ][ k ] * F[ k ][ j ];
		}
	//Euler of RotEuler (common.h): R = Ry(y) * Rx(x) * Rz(z)
	float x = asinf( Clamp( -R[ 1 ][ 2 ], -1.0f, 1.0f ) ), y, z;
	if( fabsf( R[ 1 ][ 2 ] ) < 0.99995f )
	{
		y = atan2f( R[ 0 ][ 2 ], R[ 2 ][ 2 ] );
		z = atan2f( R[ 1 ][ 0 ], R[ 1 ][ 1 ] );
	}
	else
	{
		y = atan2f( -R[ 2 ][ 0 ], R[ 0 ][ 0 ] );
		z = 0;
	}
	const V3 e1( Wrap180( x / kDeg ), Wrap180( y / kDeg ), Wrap180( z / kDeg ) );
	//the same rotation written the other way: the one with less yaw / roll reads better ("180 0 0" = hanging)
	const V3 e2( Wrap180( 180.0f - x / kDeg ), Wrap180( y / kDeg + 180.0f ), Wrap180( z / kDeg + 180.0f ) );
	rot = fabsf( e2.y ) + fabsf( e2.z ) + 0.01f < fabsf( e1.y ) + fabsf( e1.z ) ? e2 : e1;
}

std::string ChildText( const XmlNode* n, const char* name )
{
	const XmlNode* c = n->Child( name );
	return c ? Trim( c->text ) : std::string();
}
//"Robe Lighting@Robin MegaPointe@2023-01-01.gdtf" -> "Robe Lighting Robin MegaPointe"
std::string SpecName( std::string spec )
{
	if( spec.size() > 5 && ToLower( spec.substr( spec.size() - 5 ) ) == ".gdtf" ) spec.resize( spec.size() - 5 );
	const size_t a = spec.find( '@' );
	if( a == std::string::npos ) return spec;
	const size_t b = spec.find( '@', a + 1 );
	return Trim( spec.substr( 0, a ) ) + " " + Trim( spec.substr( a + 1, b == std::string::npos ? std::string::npos : b - a - 1 ) );
}
std::string SafeFileName( std::string s )
{
	for( char& c : s )
		if( strchr( "\\/:*?\"<>|", c ) || (unsigned char)c < 32 ) c = '_';
	return s;
}
struct MvrCtx
{
	const ZipArchive* zip = nullptr;
	Library* lib          = nullptr;
	std::string gdtfDir;
	ScanResult* res = nullptr;
	MvrInfo info;
	std::map< std::string, std::string > specDef;//GDTFSpec -> library id ("" = not loadable)
};
//lamp type of a GDTFSpec: the file of the archive goes to library\gdtf (an existing file of that name stays) and is loaded
const FixtureDef* MvrDef( MvrCtx& c, const std::string& spec )
{
	if( spec.empty() ) return nullptr;
	auto it = c.specDef.find( spec );
	if( it != c.specDef.end() ) return it->second.empty() ? nullptr : c.lib->Find( it->second );
	c.specDef[ spec ] = "";
	std::string file = spec;
	if( file.size() < 5 || ToLower( file.substr( file.size() - 5 ) ) != ".gdtf" ) file += ".gdtf";
	const std::string safe = SafeFileName( file );
	if( const FixtureDef* have = c.lib->Find( "gdtf/" + safe ) )
	{
		c.specDef[ spec ] = have->id;
		return have;
	}
	const ZipArchive::Entry* e = c.zip->Find( file );
	if( !e ) e = c.zip->Find( spec );
	std::vector< uint8_t > bytes;
	if( !e || !c.zip->Extract( *e, bytes ) || bytes.empty() || c.gdtfDir.empty() ) return nullptr;
	CreateDirectoryW( Widen( c.gdtfDir ).c_str(), nullptr );
	const std::string dst = c.gdtfDir + "\\" + safe;
	std::vector< uint8_t > old;
	const bool existed = ReadFile( dst, old );
	if( !existed && !WriteText( dst, std::string( bytes.begin(), bytes.end() ) ) ) return nullptr;
	const FixtureDef* d = c.lib->LoadGdtf( dst );
	if( !d )
	{
		++c.info.gdtfFailed;
		Log( "mvr: gdtf %s: %s", file.c_str(), c.lib->lastError.c_str() );
		if( !existed ) DeleteFileW( Widen( dst ).c_str() );
		return nullptr;
	}
	++c.info.gdtfLoaded;
	c.specDef[ spec ] = d->id;
	return d;
}
void MvrFixture( MvrCtx& c, const XmlNode* n, const Mat& world, bool hasMat )
{
	ScanRow r;
	r.img  = -1;
	r.name = Trim( n->Attr( "name" ) );
	const std::string spec = ChildText( n, "GDTFSpec" );
	r.mode                 = ChildText( n, "GDTFMode" );
	//number: FixtureID, else the numeric id of newer files, else the unit number
	for( const char* k : { "FixtureID", "FixtureIDNumeric", "UnitNumber" } )
	{
		const std::string t = ChildText( n, k );
		if( AllDigits( t ) && atoi( t.c_str() ) > 0 ) { r.id = atoi( t.c_str() ); break; }
	}
	//address: break 0 (the first one); absolute ((universe - 1) * 512 + address) or "universe.address"
	if( const XmlNode* as = n->Child( "Addresses" ) )
	{
		const XmlNode* pick = nullptr;
		for( auto* a : as->Children( "Address" ) )
			if( !pick || a->Attr( "break" ) == "0" ) { pick = a; if( a->Attr( "break" ) == "0" ) break; }
		if( pick )
		{
			r.addrText         = Trim( pick->text );
			const size_t dot   = r.addrText.find( '.' );
			if( dot != std::string::npos )
			{
				r.universe = atoi( r.addrText.c_str() );
				r.address  = atoi( r.addrText.c_str() + dot + 1 );
			}
			else
			{
				const long v = atol( r.addrText.c_str() );
				if( v >= 1 ) { r.universe = (int)( ( v - 1 ) / 512 ) + 1; r.address = (int)( ( v - 1 ) % 512 ) + 1; }
			}
			if( r.universe < 1 || r.address < 1 || r.address > 512 ) r.universe = r.address = 0;
		}
	}
	if( r.address <= 0 )
	{
		r.universe = std::max( 1, r.universe );
		r.warn.push_back( "Keine DMX-Adresse" );
		++c.info.noAddress;
	}
	const FixtureDef* d = MvrDef( c, spec );
	if( d )
	{
		r.defId = d->id;
		r.type  = d->manufacturer.empty() ? d->name : d->manufacturer + " " + d->name;
		const int m = d->FindMode( r.mode );
		if( m >= 0 ) r.footprint = d->modes[ m ].Footprint();
	}
	else
		r.type = spec.empty() ? r.name : SpecName( spec );
	if( r.footprint == 0 ) r.footprint = ScanParseFootprint( r.mode );
	if( hasMat )
	{
		r.hasPos = true;
		MatToLs( world, r.pos, r.rot );
		if( Len( r.pos ) > 0.001f ) c.info.positions = true;
	}
	++c.info.fixtures;
	c.res->rows.push_back( std::move( r ) );
}
//scene tree: every object with a Matrix moves what is inside it (layers, groups, trusses with lamps on them)
void MvrWalk( MvrCtx& c, const XmlNode* n, const Mat& parent, bool parentHas, int depth )
{
	if( depth > 64 ) return;
	for( auto& kp : n->kids )
	{
		const XmlNode* k = kp.get();
		Mat world        = parent;
		bool has         = parentHas;
		if( const XmlNode* mx = k->Child( "Matrix" ) )
		{
			Mat local;
			if( ParseMat( mx->text, local ) ) { world = MatMul( parent, local ); has = true; }
		}
		if( k->name == "Fixture" ) MvrFixture( c, k, world, has );
		MvrWalk( c, k, world, has, depth + 1 );
	}
}
}//namespace

bool PatchMvrMatrix( const std::string& text, V3& pos, V3& rotDeg )
{
	Mat m;
	if( !ParseMat( text, m ) ) return false;
	MatToLs( m, pos, rotDeg );
	return true;
}

bool PatchReadMvr( const std::string& path, Library& lib, const std::string& gdtfDir, ScanResult& res, MvrInfo* info, std::string* err )
{
	auto fail = [ & ]( const char* m ) { if( err ) *err = m; return false; };
	ZipArchive zip;
	if( !zip.Open( path ) ) return fail( "Datei ist keine MVR-Datei (ZIP-Archiv nicht lesbar)" );
	const ZipArchive::Entry* e = zip.Find( "GeneralSceneDescription.xml" );
	std::vector< uint8_t > xml;
	if( !e || !zip.Extract( *e, xml ) ) return fail( "MVR ohne GeneralSceneDescription.xml" );
	std::string xerr;
	auto doc = ParseXml( std::string( xml.begin(), xml.end() ), &xerr );
	if( !doc ) return fail( "MVR: Szenenbeschreibung nicht lesbar" );
	MvrCtx c;
	c.zip     = &zip;
	c.lib     = &lib;
	c.gdtfDir = gdtfDir;
	c.res     = &res;
	for( auto& en : zip.entries )
		if( en.name.size() > 5 && ToLower( en.name.substr( en.name.size() - 5 ) ) == ".gdtf" ) ++c.info.gdtfInFile;
	if( const XmlNode* root = doc->Child( "GeneralSceneDescription" ) )
	{
		c.info.provider = Trim( root->Attr( "provider" ) );
		const std::string v = Trim( root->Attr( "providerVersion" ) );
		if( !v.empty() && !c.info.provider.empty() ) c.info.provider += " " + v;
	}
	res.engine = "mvr";
	MvrWalk( c, doc.get(), Mat(), false, 0 );
	res.rowsRead = c.info.fixtures;
	//plan order: by number, lamps without a number behind them in file order
	std::stable_sort( res.rows.begin(), res.rows.end(), []( const ScanRow& a, const ScanRow& b ) { return ( a.id > 0 ? a.id : 1 << 30 ) < ( b.id > 0 ? b.id : 1 << 30 ); } );
	char b[ 256 ];
	snprintf( b, sizeof( b ), "MVR%s%s: %d fixtures, %d gdtf in file, %d loaded, %d failed, %d without address\n", c.info.provider.empty() ? "" : " ", c.info.provider.c_str(), c.info.fixtures, c.info.gdtfInFile,
	          c.info.gdtfLoaded, c.info.gdtfFailed, c.info.noAddress );
	res.log += b;
	if( info ) *info = c.info;
	if( res.rows.empty() ) return fail( "MVR enthält keine Lampen (Fixture-Objekte)" );
	return true;
}

void PatchApplyDefIds( const ScanResult& res, const Library& lib, std::vector< ScanGroup >& groups )
{
	for( auto& g : groups )
	{
		if( g.rows.empty() ) continue;
		const std::string& id = res.rows[ g.rows[ 0 ] ].defId;
		const FixtureDef* d   = id.empty() ? nullptr : lib.Find( id );
		if( !d || d->modes.empty() ) continue;
		g.cands.erase( std::remove_if( g.cands.begin(), g.cands.end(), [ & ]( const ScanCand& c ) { return c.def == d; } ), g.cands.end() );
		int mode = d->FindMode( g.modeText );
		if( mode < 0 )
			for( int m = 0; m < (int)d->modes.size(); ++m )
				if( Key( d->modes[ m ].name ) == Key( g.modeText ) ) mode = m;
		if( mode < 0 && g.footprint > 0 )
			for( int m = 0; m < (int)d->modes.size(); ++m )
				if( d->modes[ m ].Footprint() == g.footprint ) mode = m;
		if( mode < 0 ) mode = 0;
		g.cands.insert( g.cands.begin(), ScanCand{ d, mode, 1.0f } );
		g.pick = 0;
		g.mode = mode;
		if( g.footprint <= 0 ) g.footprint = d->modes[ mode ].Footprint();
	}
}

//================================================================ CSV
const char* PatchCsvColName( CsvCol c )
{
	static const char* n[] = { "(ignorieren)", "Nr.", "Name", "Hersteller", "Lampentyp", "Modus", "Universe", "Adresse", "Kanalzahl" };
	return n[ Clamp( (int)c, 0, (int)CsvCol::Count - 1 ) ];
}
namespace
{
//file bytes -> UTF-8
std::string DecodeText( const std::vector< uint8_t >& b, std::string& enc )
{
	std::string o;
	if( b.size() >= 2 && ( ( b[ 0 ] == 0xFF && b[ 1 ] == 0xFE ) || ( b[ 0 ] == 0xFE && b[ 1 ] == 0xFF ) ) )
	{
		enc           = "UTF-16";
		const bool le = b[ 0 ] == 0xFF;
		for( size_t i = 2; i + 1 < b.size(); i += 2 )
		{
			unsigned cp = le ? b[ i ] | ( b[ i + 1 ] << 8 ) : b[ i + 1 ] | ( b[ i ] << 8 );
			if( cp >= 0xD800 && cp < 0xDC00 && i + 3 < b.size() )
			{
				const unsigned lo = le ? b[ i + 2 ] | ( b[ i + 3 ] << 8 ) : b[ i + 3 ] | ( b[ i + 2 ] << 8 );
				if( lo >= 0xDC00 && lo < 0xE000 ) { cp = 0x10000 + ( ( cp - 0xD800 ) << 10 ) + ( lo - 0xDC00 ); i += 2; }
			}
			Utf8Add( o, cp );
		}
		return o;
	}
	size_t skip = b.size() >= 3 && b[ 0 ] == 0xEF && b[ 1 ] == 0xBB && b[ 2 ] == 0xBF ? 3 : 0;
	o.assign( (const char*)b.data() + skip, b.size() - skip );
	if( ValidUtf8( o ) ) { enc = "UTF-8"; return o; }
	//Windows-1252 (Excel "CSV" on German / English Windows)
	enc = "Windows-1252";
	static const uint16_t hi[ 32 ] = { 0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
		                               0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };
	std::string u;
	for( unsigned char c : o ) Utf8Add( u, c >= 0x80 && c < 0xA0 ? hi[ c - 0x80 ] : c );
	return u;
}
//one table: quoted cells ("a;b", "" = quote), line breaks inside quotes
std::vector< std::vector< std::string > > SplitCsv( const std::string& s, char delim, int maxRows = 1 << 30 )
{
	std::vector< std::vector< std::string > > rows;
	std::vector< std::string > row;
	std::string cell;
	bool quoted = false, any = false;
	auto endRow = [ & ]() {
		row.push_back( Trim( cell ) );
		cell.clear();
		bool empty = true;
		for( auto& c : row ) empty = empty && c.empty();
		if( !empty ) rows.push_back( row );
		row.clear();
		any = false;
	};
	for( size_t i = 0; i < s.size() && (int)rows.size() < maxRows; ++i )
	{
		const char c = s[ i ];
		if( quoted )
		{
			if( c == '"' )
			{
				if( i + 1 < s.size() && s[ i + 1 ] == '"' ) { cell += '"'; ++i; }
				else quoted = false;
			}
			else cell += c;
			continue;
		}
		if( c == '"' && Trim( cell ).empty() ) { quoted = true; cell.clear(); any = true; }
		else if( c == delim ) { row.push_back( Trim( cell ) ); cell.clear(); any = true; }
		else if( c == '\n' || c == '\r' )
		{
			if( c == '\r' && i + 1 < s.size() && s[ i + 1 ] == '\n' ) ++i;
			if( any || !cell.empty() || !row.empty() ) endRow();
		}
		else { cell += c; any = true; }
	}
	if( any || !cell.empty() || !row.empty() ) endRow();
	return rows;
}
char GuessDelim( const std::string& s )
{
	char best      = ';';
	int bestScore  = 0;
	for( char d : { ';', '\t', ',', '|' } )
	{
		auto rows = SplitCsv( s, d, 40 );
		std::map< int, int > hist;
		for( auto& r : rows )
			if( r.size() > 1 ) ++hist[ (int)r.size() ];
		int mode = 0, lines = 0;
		for( auto& h : hist )
			if( h.second > lines || ( h.second == lines && h.first > mode ) ) { mode = h.first; lines = h.second; }
		const int score = lines * 100 + std::min( mode, 99 );
		if( score > bestScore ) { bestScore = score; best = d; }
	}
	return best;
}
//column of a header cell
CsvCol HeaderCol( const std::string& cell )
{
	const std::string k = Key( cell );
	if( k.empty() || k.size() > 40 ) return CsvCol::Ignore;
	struct Rule { CsvCol c; const char* contains; const char* exact; };
	//order matters: "Channel Count" before "Channel", "DMX Mode" before "DMX", "Fixture Name" / "Fixture ID" before "Fixture"
	static const Rule rules[] = {
		{ CsvCol::Channels, "footprint|kanalzahl|kanalanzahl|numchannels|ofchannels|channelcount|chcount|anzahlkan|dmxchannels", "channels|kanale|chs" },
		{ CsvCol::Universe, "univers", "uni|univ|u|dmxuni|line|dmxline" },
		{ CsvCol::Mode, "mode|modus|personality", "" },
		{ CsvCol::Maker, "manufactur|herstell|vendor", "make|mfr|mfg|brand|marke" },
		{ CsvCol::Address, "address|adresse|addr", "dmx|patch|start|dmxstart|startkanal|startchannel|dmxpatch|dmxchannel|dmxkanal" },
		{ CsvCol::Id, "fixtureid|geratenr|geraetenr|headno|headnumber|lampennr|unitnumber|fixtureno|fixturenumber|fixturenr", "id|fid|nr|no|num|number|nummer|head|channel|chan|ch|kanal|kreis|unit" },
		{ CsvCol::Name, "name|label|bezeichn|beschreib|purpose|descr", "" },
		{ CsvCol::Type, "type|typ|model|modell|fixture|gerat|geraet|device|profil|scheinwerfer|lampe|instrument", "" },
	};
	auto in = [ & ]( const char* list, bool exact ) {
		for( const char* p = list; *p; )
		{
			const char* e = strchr( p, '|' );
			const std::string w = e ? std::string( p, e ) : std::string( p );
			if( !w.empty() && ( exact ? k == w : k.find( w ) != std::string::npos ) ) return true;
			if( !e ) break;
			p = e + 1;
		}
		return false;
	};
	const bool model = k.find( "model" ) != std::string::npos;//"Model" is not a "Mode"
	for( auto& r : rules )
	{
		if( r.c == CsvCol::Mode && model ) continue;
		if( in( r.exact, true ) || in( r.contains, false ) ) return r.c;
	}
	return CsvCol::Ignore;
}
bool HasSepAddress( const std::string& s )
{
	//digits, one of . / : -, digits ("1.051", "2/17")
	size_t i = 0;
	while( i < s.size() && isdigit( (unsigned char)s[ i ] ) ) ++i;
	if( i == 0 || i >= s.size() || !strchr( "./:-", s[ i ] ) ) return false;
	const size_t j = i + 1;
	return j < s.size() && AllDigits( s.substr( j ) );
}
bool HasLetter( const std::string& s )
{
	for( unsigned char c : s )
		if( isalpha( c ) || c >= 0x80 ) return true;
	return false;
}
}//namespace

void PatchCsvSplit( CsvTable& t )
{
	t.rows = SplitCsv( t.text, t.delim );
	size_t n = 0;
	for( auto& r : t.rows ) n = std::max( n, r.size() );
	n = std::min< size_t >( n, 64 );
	for( auto& r : t.rows ) r.resize( n );
	t.cols.assign( n, CsvCol::Ignore );
	t.header = -1;
}
void PatchCsvGuess( CsvTable& t )
{
	const int n = t.Columns();
	t.cols.assign( n, CsvCol::Ignore );
	t.header = -1;
	//header: the first row with at least two known column names, one of them type / address / number
	for( int r = 0; r < (int)t.rows.size() && r < 15 && t.header < 0; ++r )
	{
		std::vector< CsvCol > c( n, CsvCol::Ignore );
		bool used[ (int)CsvCol::Count ] = {};
		int found = 0;
		for( int k = 0; k < n; ++k )
		{
			const CsvCol h = HeaderCol( t.rows[ r ][ k ] );
			if( h == CsvCol::Ignore || used[ (int)h ] ) continue;
			used[ (int)h ] = true;
			c[ k ]         = h;
			++found;
		}
		if( found >= 2 && ( used[ (int)CsvCol::Type ] || used[ (int)CsvCol::Address ] || used[ (int)CsvCol::Id ] ) )
		{
			t.header = r;
			t.cols   = c;
		}
	}
	if( t.header >= 0 || t.rows.empty() ) return;
	//no header: columns by what is in them
	const int rows = std::min( (int)t.rows.size(), 60 );
	std::vector< int > nInt( n, 0 ), nSep( n, 0 ), nCh( n, 0 ), nTxt( n, 0 ), len( n, 0 );
	for( int r = 0; r < rows; ++r )
		for( int k = 0; k < n; ++k )
		{
			const std::string& s = t.rows[ r ][ k ];
			if( s.empty() ) continue;
			if( AllDigits( s ) ) ++nInt[ k ];
			else if( HasSepAddress( s ) ) ++nSep[ k ];
			else if( ScanParseFootprint( s ) > 0 ) ++nCh[ k ];
			else if( HasLetter( s ) ) { ++nTxt[ k ]; len[ k ] += (int)s.size(); }
		}
	auto pick = [ & ]( const std::vector< int >& cnt, int minCount, CsvCol c ) {
		int best = -1;
		for( int k = 0; k < n; ++k )
			if( t.cols[ k ] == CsvCol::Ignore && cnt[ k ] >= minCount && ( best < 0 || cnt[ k ] > cnt[ best ] ) ) best = k;
		if( best >= 0 ) t.cols[ best ] = c;
		return best >= 0;
	};
	const int most = std::max( 1, rows * 6 / 10 );
	const bool sep = pick( nSep, most, CsvCol::Address );
	pick( nCh, std::max( 1, rows / 2 ), CsvCol::Mode );
	//whole numbers: the first such column is the lamp number, the next one the address (when there is no "1.051" column)
	for( int k = 0, ints = 0; k < n; ++k )
		if( t.cols[ k ] == CsvCol::Ignore && nInt[ k ] >= most )
		{
			if( ints == 0 ) t.cols[ k ] = CsvCol::Id;
			else if( ints == 1 && !sep ) t.cols[ k ] = CsvCol::Address;
			++ints;
		}
	//text: the longest column is the lamp type, the next one the name
	for( CsvCol c : { CsvCol::Type, CsvCol::Name } )
	{
		int best = -1;
		for( int k = 0; k < n; ++k )
			if( t.cols[ k ] == CsvCol::Ignore && nTxt[ k ] >= most && ( best < 0 || len[ k ] > len[ best ] ) ) best = k;
		if( best >= 0 ) t.cols[ best ] = c;
	}
}
void PatchCsvParse( const std::string& utf8, CsvTable& t )
{
	t.text  = utf8;
	t.delim = GuessDelim( utf8 );
	PatchCsvSplit( t );
	PatchCsvGuess( t );
}
bool PatchReadCsv( const std::string& path, CsvTable& t, std::string* err )
{
	std::vector< uint8_t > b;
	if( !ReadFile( path, b ) ) { if( err ) *err = "Datei nicht lesbar"; return false; }
	if( b.size() > 8u * 1024 * 1024 ) { if( err ) *err = "Datei zu groß für eine Patchliste"; return false; }
	//binary files (zip, xlsx, pdf) are not tables
	int zeros = 0;
	const bool utf16 = b.size() >= 2 && ( ( b[ 0 ] == 0xFF && b[ 1 ] == 0xFE ) || ( b[ 0 ] == 0xFE && b[ 1 ] == 0xFF ) );
	for( size_t i = 0; i < b.size() && i < 4096; ++i ) zeros += b[ i ] == 0;
	if( ( zeros > 0 && !utf16 ) || ( b.size() >= 4 && b[ 0 ] == 'P' && b[ 1 ] == 'K' ) )
	{
		if( err ) *err = "Keine Texttabelle (CSV). Excel-Dateien bitte als CSV speichern.";
		return false;
	}
	std::string enc;
	const std::string text = DecodeText( b, enc );
	PatchCsvParse( text, t );
	t.encoding = enc;
	if( t.rows.empty() || t.Columns() < 1 ) { if( err ) *err = "Datei enthält keine Tabelle"; return false; }
	return true;
}
void PatchCsvRows( const CsvTable& t, ScanResult& res )
{
	res        = ScanResult();
	res.engine = "csv";
	int col[ (int)CsvCol::Count ];
	for( int& c : col ) c = -1;
	for( int k = 0; k < t.Columns(); ++k )
		if( t.cols[ k ] != CsvCol::Ignore && col[ (int)t.cols[ k ] ] < 0 ) col[ (int)t.cols[ k ] ] = k;
	auto cell = [ & ]( const std::vector< std::string >& r, CsvCol c ) -> const std::string& {
		static const std::string empty;
		const int k = col[ (int)c ];
		return k >= 0 && k < (int)r.size() ? r[ k ] : empty;
	};
	//universes counted from 0 (Art-Net): one up
	bool zeroBased = false;
	for( int r = t.header + 1; r < (int)t.rows.size(); ++r )
		zeroBased = zeroBased || cell( t.rows[ r ], CsvCol::Universe ) == "0";
	for( int r = t.header + 1; r < (int)t.rows.size(); ++r )
	{
		const std::vector< std::string >& in = t.rows[ r ];
		ScanRow o;
		o.img = -1;
		o.y   = (float)r;
		const std::string &type = cell( in, CsvCol::Type ), &maker = cell( in, CsvCol::Maker ), &addr = cell( in, CsvCol::Address ), &uni = cell( in, CsvCol::Universe );
		o.name = cell( in, CsvCol::Name );
		o.mode = cell( in, CsvCol::Mode );
		o.type = maker.empty() || ToLower( type ).rfind( ToLower( maker ), 0 ) == 0 ? type : ( type.empty() ? maker : maker + " " + type );
		o.id   = std::max( 0, FirstInt( cell( in, CsvCol::Id ) ) );
		o.addrText = addr;
		int u = 0, a = 0;
		if( !addr.empty() ) ScanParseAddress( addr, u, a );
		int uc = -1;
		if( !uni.empty() )
		{
			uc = FirstInt( uni );
			if( uc < 0 && uni.size() == 1 && isalpha( (unsigned char)uni[ 0 ] ) ) uc = toupper( (unsigned char)uni[ 0 ] ) - 'A' + 1;//lines A, B, C ...
			else if( uc >= 0 && zeroBased ) ++uc;
		}
		//an own universe column wins over "1" assumed for a plain address; an absolute address (563) keeps its universe
		o.address  = a;
		o.universe = uc > 0 && !( u > 1 && FirstInt( addr ) > 512 ) ? uc : ( u > 0 ? u : 1 );
		const int chn = FirstInt( cell( in, CsvCol::Channels ) );
		o.footprint   = chn > 0 && chn <= 512 ? chn : ScanParseFootprint( o.mode );
		if( o.type.empty() && o.name.empty() && a <= 0 ) { ++res.dropped; continue; }//empty / summary lines
		if( a <= 0 ) o.warn.push_back( addr.empty() ? "Keine DMX-Adresse" : "Adresse nicht lesbar" );
		res.rows.push_back( std::move( o ) );
	}
	res.rowsRead = (int)res.rows.size();
	ScanFillFootprints( res );
	char b[ 200 ];
	snprintf( b, sizeof( b ), "CSV %s, delimiter '%s', header row %d, %d columns: %d fixtures, %d lines skipped\n", t.encoding.c_str(), t.delim == '\t' ? "tab" : std::string( 1, t.delim ).c_str(), t.header + 1, t.Columns(),
	          (int)res.rows.size(), res.dropped );
	res.log = b;
}

//================================================================ ZIP (stored)
std::vector< uint8_t > PatchZipStored( const std::vector< std::pair< std::string, std::string > >& files )
{
	static uint32_t tab[ 256 ];
	if( !tab[ 1 ] )
		for( uint32_t i = 0; i < 256; ++i )
		{
			uint32_t c = i;
			for( int k = 0; k < 8; ++k ) c = c & 1 ? 0xEDB88320u ^ ( c >> 1 ) : c >> 1;
			tab[ i ] = c;
		}
	std::vector< uint8_t > out, cd;
	auto p16 = []( std::vector< uint8_t >& v, uint32_t x ) { v.push_back( (uint8_t)x ); v.push_back( (uint8_t)( x >> 8 ) ); };
	auto p32 = [ & ]( std::vector< uint8_t >& v, uint32_t x ) { p16( v, x & 0xFFFF ); p16( v, x >> 16 ); };
	for( auto& f : files )
	{
		uint32_t crc = 0xFFFFFFFFu;
		for( unsigned char c : f.second ) crc = tab[ ( crc ^ c ) & 255 ] ^ ( crc >> 8 );
		crc ^= 0xFFFFFFFFu;
		const uint32_t off = (uint32_t)out.size(), n = (uint32_t)f.second.size();
		p32( out, 0x04034b50 ); p16( out, 20 ); p16( out, 0 ); p16( out, 0 ); p16( out, 0 ); p16( out, 0x21 );
		p32( out, crc ); p32( out, n ); p32( out, n ); p16( out, (uint32_t)f.first.size() ); p16( out, 0 );
		out.insert( out.end(), f.first.begin(), f.first.end() );
		out.insert( out.end(), f.second.begin(), f.second.end() );
		p32( cd, 0x02014b50 ); p16( cd, 20 ); p16( cd, 20 ); p16( cd, 0 ); p16( cd, 0 ); p16( cd, 0 ); p16( cd, 0x21 );
		p32( cd, crc ); p32( cd, n ); p32( cd, n ); p16( cd, (uint32_t)f.first.size() ); p16( cd, 0 ); p16( cd, 0 ); p16( cd, 0 ); p16( cd, 0 );
		p32( cd, 0 ); p32( cd, off );
		cd.insert( cd.end(), f.first.begin(), f.first.end() );
	}
	const uint32_t cdOff = (uint32_t)out.size(), cdLen = (uint32_t)cd.size();
	out.insert( out.end(), cd.begin(), cd.end() );
	p32( out, 0x06054b50 ); p16( out, 0 ); p16( out, 0 ); p16( out, (uint32_t)files.size() ); p16( out, (uint32_t)files.size() );
	p32( out, cdLen ); p32( out, cdOff ); p16( out, 0 );
	return out;
}

//================================================================ command line
//LightStage.exe --patchfile list.mvr|list.csv report.txt : what is read from the file, without a window
int PatchFileCli( const std::string& file, const std::string& outPath )
{
	Library lib;
	lib.LoadAll( ExeDir() + "\\library" );
	ScanResult res;
	std::string rep, err;
	const std::string l = ToLower( file );
	bool ok;
	if( l.size() > 4 && l.substr( l.size() - 4 ) == ".mvr" )
	{
		MvrInfo info;
		ok = PatchReadMvr( file, lib, "", res, &info, &err );//no folder: nothing is written into the library
	}
	else
	{
		CsvTable t;
		ok = PatchReadCsv( file, t, &err );
		if( ok )
		{
			PatchCsvRows( t, res );
			rep += "COLS";
			for( int k = 0; k < t.Columns(); ++k ) rep += std::string( " | " ) + PatchCsvColName( t.cols[ k ] );
			rep += "\n";
		}
	}
	if( !ok ) rep += "ERR " + err + "\n";
	rep += res.log;
	for( auto& r : res.rows )
	{
		char b[ 640 ];
		snprintf( b, sizeof( b ), "ROW %d | %s | %s | %s | %d-%03d | fp %d", r.id, r.type.c_str(), r.mode.c_str(), r.name.c_str(), r.universe, r.address, r.footprint );
		rep += b;
		if( r.hasPos ) { snprintf( b, sizeof( b ), " | pos %.2f %.2f %.2f rot %.1f %.1f %.1f", r.pos.x, r.pos.y, r.pos.z, r.rot.x, r.rot.y, r.rot.z ); rep += b; }
		if( !r.defId.empty() ) rep += " | " + r.defId;
		if( !r.warn.empty() ) rep += " | " + r.warn[ 0 ];
		rep += "\n";
	}
	std::vector< ScanGroup > gs = ScanGroupRows( res, lib );
	PatchApplyDefIds( res, lib, gs );
	for( auto& g : gs )
	{
		char b[ 640 ];
		if( g.pick >= 0 )
			snprintf( b, sizeof( b ), "TYPE %s [%s] x%d -> %s %s, mode %s (%d ch), %.0f %%\n", g.type.c_str(), g.modeText.c_str(), (int)g.rows.size(), g.cands[ g.pick ].def->manufacturer.c_str(), g.cands[ g.pick ].def->name.c_str(),
			          g.cands[ g.pick ].def->modes[ g.mode ].name.c_str(), g.cands[ g.pick ].def->modes[ g.mode ].Footprint(), g.Score() * 100 );
		else
			snprintf( b, sizeof( b ), "TYPE %s [%s] x%d -> new: %s %s, %d ch (%s)\n", g.type.c_str(), g.modeText.c_str(), (int)g.rows.size(), g.ed.manufacturer.c_str(), g.ed.name.c_str(), g.ed.Footprint( 0 ), ScanEdSummary( g.ed ).c_str() );
		rep += b;
	}
	WriteText( outPath, rep );
	return ok ? 0 : 1;
}
}//namespace ls
