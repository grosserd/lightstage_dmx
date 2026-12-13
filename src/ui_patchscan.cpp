// 2.2: patch plan import window - photos / screenshots of a patch list -> check -> lamps in the show (patchscan.h)
#include "app.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <GL/glew.h>
#include <map>
#include <set>
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <wincrypt.h>
#else
#include "platform/win32_compat.h"
#endif

namespace ls
{
namespace
{
const ImVec4 kOk( 0.45f, 0.85f, 0.5f, 1 ), kWarn( 1.0f, 0.75f, 0.3f, 1 ), kBad( 1.0f, 0.42f, 0.38f, 1 ), kNew( 0.45f, 0.7f, 1.0f, 1 );

unsigned MakeTexture( const ScanImage& im )
{
	if( im.rgba.empty() ) return 0;
	GLuint t = 0;
	glGenTextures( 1, &t );
	glBindTexture( GL_TEXTURE_2D, t );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, im.w, im.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data() );
	glBindTexture( GL_TEXTURE_2D, 0 );
	return t;
}
std::string B64Enc( const std::vector< uint8_t >& d )
{
	static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string o;
	for( size_t i = 0; i < d.size(); i += 3 )
	{
		uint32_t v = (uint32_t)d[ i ] << 16 | ( i + 1 < d.size() ? (uint32_t)d[ i + 1 ] << 8 : 0 ) | ( i + 2 < d.size() ? d[ i + 2 ] : 0 );
		o += t[ v >> 18 & 63 ];
		o += t[ v >> 12 & 63 ];
		o += i + 1 < d.size() ? t[ v >> 6 & 63 ] : '=';
		o += i + 2 < d.size() ? t[ v & 63 ] : '=';
	}
	return o;
}
std::vector< uint8_t > B64Dec( const std::string& s )
{
	std::vector< uint8_t > o;
	uint32_t v = 0;
	int n      = 0;
	for( char c : s )
	{
		int x = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
		if( x < 0 ) continue;
		v = v << 6 | (uint32_t)x;
		if( ( n += 6 ) >= 8 ) { n -= 8; o.push_back( (uint8_t)( v >> n & 255 ) ); }
	}
	return o;
}
//Kind of a lamp type for the automatic placement: 0 hanging (truss), 1 floor (bars, hazers), 2 moving head
int PlaceClass( const FixtureDef* d, const EdFixture* ed )
{
	if( d )
	{
		if( d->kind == Kind::Bar || d->kind == Kind::Hazer ) return 1;
		if( d->kind == Kind::MovingHead || d->kind == Kind::Scanner ) return 2;
		return 0;
	}
	if( ed )
	{
		if( ed->category == 3 || ed->category == 6 ) return 1;
		if( ed->category == 1 || ed->category == 2 ) return 2;
	}
	return 0;
}
}//namespace

//---------------------------------------------------------------- API key (settings.json): DPAPI on Windows
std::string ScanProtectKey( const std::string& key )
{
	if( key.empty() ) return "";
#ifdef _WIN32
	DATA_BLOB in{ (DWORD)key.size(), (BYTE*)key.data() }, out{};
	if( CryptProtectData( &in, L"LightStage", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out ) )
	{
		std::vector< uint8_t > v( out.pbData, out.pbData + out.cbData );
		LocalFree( out.pbData );
		return "dpapi:" + B64Enc( v );
	}
#endif
	return "plain:" + key;
}
std::string ScanUnprotectKey( const std::string& s )
{
	if( s.rfind( "plain:", 0 ) == 0 ) return s.substr( 6 );
#ifdef _WIN32
	if( s.rfind( "dpapi:", 0 ) == 0 )
	{
		std::vector< uint8_t > v = B64Dec( s.substr( 6 ) );
		DATA_BLOB in{ (DWORD)v.size(), v.data() }, out{};
		if( CryptUnprotectData( &in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out ) )
		{
			std::string k( (char*)out.pbData, out.cbData );
			LocalFree( out.pbData );
			return k;
		}
	}
#endif
	return "";
}

//---------------------------------------------------------------- state
void App::ScanOpen()
{
	scan_.open = true;
}
//patch list from a file: MVR (lamps, addresses, places, GDTF lamp types) or a CSV / text table of a console
bool App::ScanOpenFile( const std::string& path )
{
	if( scan_.state == 1 || scan_.state == 3 ) return false;
	const std::string l = ToLower( path );
	const bool mvr      = l.size() > 4 && l.compare( l.size() - 4, 4, ".mvr" ) == 0;
	ScanResult res;
	MvrInfo info;
	CsvTable csv;
	std::string err;
	bool ok;
	if( mvr )
	{
		std::lock_guard< std::recursive_mutex > engineGuard( engineLock_ );//GDTF lamp types go into the library
		ok = PatchReadMvr( path, lib, exeDir + "\\library\\gdtf", res, &info, &err );
	}
	else
	{
		ok = PatchReadCsv( path, csv, &err );
		if( ok ) PatchCsvRows( csv, res );
	}
	if( !ok )
	{
		SetStatus( L( "Patchliste nicht lesbar: " ) + FileName( path ) + " (" + Ls( err ) + ")" );
		return false;
	}
	ScanClose();
	scan_.source = mvr ? 1 : 2;
	scan_.file   = path;
	scan_.mvr    = info;
	scan_.csv    = std::move( csv );
	scan_.usePos = info.positions;
	scan_.res    = std::move( res );
	scan_.have   = true;
	scan_.rowOn.clear();
	for( auto& r : scan_.res.rows ) scan_.rowOn.push_back( r.address > 0 );//lamps without an address: off until one is typed in
	ScanRebuildGroups();
	scan_.open = true;
	char b[ 200 ];
	snprintf( b, sizeof( b ), L( "Patchliste gelesen: %d Lampen, %d Lampentypen" ), (int)scan_.res.rows.size(), (int)scan_.groups.size() );
	SetStatus( b );
	return true;
}
void App::ScanCsvRemap()
{
	if( scan_.source != 2 ) return;
	PatchCsvRows( scan_.csv, scan_.res );
	scan_.rowOn.clear();
	for( auto& r : scan_.res.rows ) scan_.rowOn.push_back( r.address > 0 );
	scan_.editGroup = -1;
	scan_.libFor    = -1;
	ScanRebuildGroups();
}
bool App::ScanAddImage( const std::string& path )
{
	if( scan_.state == 1 || scan_.state == 3 ) return false;
	if( scan_.source != 0 ) ScanClose();//a file was open: images start a new plan
	for( auto& im : scan_.imgs )
		if( im.path == path ) return true;
	ScanImage im;
	if( !ScanLoadImage( path, im ) )
	{
		SetStatus( L( "Bild konnte nicht geladen werden: " ) + FileName( path ) + " (" + im.err + ")" );
		return false;
	}
	scan_.imgs.push_back( std::move( im ) );
	scan_.tex.push_back( MakeTexture( scan_.imgs.back() ) );
	scan_.open = true;
	return true;
}
void App::ScanRemoveImage( int i )
{
	if( i < 0 || i >= (int)scan_.imgs.size() || scan_.state == 1 || scan_.state == 3 ) return;
	if( scan_.tex[ i ] ) { GLuint t = scan_.tex[ i ]; glDeleteTextures( 1, &t ); }
	scan_.imgs.erase( scan_.imgs.begin() + i );
	scan_.tex.erase( scan_.tex.begin() + i );
}
void App::ScanClose()
{
	ScanWait();
	for( unsigned t : scan_.tex )
		if( t ) { GLuint g = t; glDeleteTextures( 1, &g ); }
	scan_.imgs.clear();
	scan_.tex.clear();
	scan_.res    = ScanResult();
	scan_.groups.clear();
	scan_.rowOn.clear();
	scan_.rowGroup.clear();
	scan_.have   = false;
	scan_.err.clear();
	scan_.open   = false;
	scan_.state  = 0;
	scan_.source = 0;
	scan_.file.clear();
	scan_.csv    = CsvTable();
	scan_.mvr    = MvrInfo();
	scan_.editGroup = -1;
	scan_.libFor    = -1;
}
void App::ScanWait()
{
	if( scan_.worker.joinable() ) scan_.worker.join();
	ScanPoll();
}
bool App::ScanStart( int engine )
{
	if( scan_.state == 1 || scan_.state == 3 || scan_.imgs.empty() ) return false;
	if( scan_.worker.joinable() ) scan_.worker.join();
	if( engine < 0 ) engine = scanKey_.empty() ? 0 : 1;
	scan_.err.clear();
	scan_.workMsg = engine == 1 ? L( "Claude liest den Patchplan..." ) : L( "Texterkennung läuft..." );
	scan_.started = Now();
	scan_.state   = 1;
	ScanAiCfg cfg;
	cfg.key   = scanKey_;
	cfg.model = scanModel_;
	std::vector< const ScanImage* > imgs;
	for( auto& im : scan_.imgs ) imgs.push_back( &im );
	scan_.worker = std::thread( [ this, engine, cfg, imgs ]() {
		ScanResult r;
		std::string err;
		bool ok = false;
		if( engine == 1 )
		{
			r.engine = "ai";
			ok       = ScanAiImages( imgs, cfg, r, &err );
			if( !ok && ScanOcrAvailable() )
			{
				//no connection / bad key: the offline recognition still gives a result
				r     = ScanResult();
				r.log = std::string( L( "KI nicht erreichbar: " ) ) + err + "\n" + L( "Stattdessen Windows-Texterkennung." ) + "\n";
				err.clear();
				ok = false;
				for( int i = 0; i < (int)imgs.size(); ++i )
				{
					std::vector< ScanWord > ws;
					std::string e;
					if( ScanOcrImage( *imgs[ i ], ws, &e ) ) { ScanParseWords( ws, i, r ); ok = true; }
					else err = e;
				}
				r.engine = "ocr";
			}
		}
		else
		{
			r.engine = "ocr";
			for( int i = 0; i < (int)imgs.size(); ++i )
			{
				std::vector< ScanWord > ws;
				std::string e;
				if( ScanOcrImage( *imgs[ i ], ws, &e ) ) { ScanParseWords( ws, i, r ); ok = true; }
				else err = e;
			}
		}
		ScanFillIds( r );
		ScanFillFootprints( r );
		scan_.pending    = std::move( r );
		scan_.pendingErr = ok ? std::string() : err;
		scan_.state      = 2;
	} );
	return true;
}
void App::ScanPoll()
{
	if( scan_.state == 2 )
	{
		if( scan_.worker.joinable() ) scan_.worker.join();
		scan_.res  = std::move( scan_.pending );
		scan_.err  = scan_.pendingErr;
		scan_.have = true;
		scan_.rowOn.assign( scan_.res.rows.size(), 1 );
		ScanRebuildGroups();
		scan_.state = 0;
		char b[ 160 ];
		snprintf( b, sizeof( b ), L( "Patchplan erkannt: %d Lampen, %d Lampentypen" ), (int)scan_.res.rows.size(), (int)scan_.groups.size() );
		SetStatus( b );
	}
	else if( scan_.state == 4 )
	{
		if( scan_.worker.joinable() ) scan_.worker.join();
		scan_.err = scan_.pendingErr;
		int n = 0;
		for( auto& h : scan_.layoutsOut )
			for( auto& g : scan_.groups )
				if( g.pick < 0 && ( ToLower( g.type ) == ToLower( h.type ) || ScanSimilarity( g.type, h.type ) > 0.9f ) )
				{
					g.ed       = ScanSuggestFixture( g.type, g.modeText, g.footprint > 0 ? g.footprint : h.footprint, &h );
					g.edSource = "KI";
					g.fromHint = true;
					++n;
				}
		scan_.state = 0;
		char b[ 128 ];
		snprintf( b, sizeof( b ), L( "Kanalbelegung von %d Lampentyp(en) von der KI übernommen" ), n );
		SetStatus( scan_.err.empty() ? b : L( "KI-Fehler: " ) + scan_.err );
	}
}
void App::ScanRebuildGroups()
{
	scan_.groups = ScanGroupRows( scan_.res, lib );
	PatchApplyDefIds( scan_.res, lib, scan_.groups );//MVR: the GDTF lamp type of the file
	scan_.rowGroup.assign( scan_.res.rows.size(), -1 );
	for( int g = 0; g < (int)scan_.groups.size(); ++g )
		for( int r : scan_.groups[ g ].rows ) scan_.rowGroup[ r ] = g;
	scan_.rowOn.resize( scan_.res.rows.size(), 1 );
}
int App::ScanRowFootprint( int row ) const
{
	if( row < 0 || row >= (int)scan_.rowGroup.size() ) return 0;
	const int g = scan_.rowGroup[ row ];
	if( g < 0 ) return 0;
	const ScanGroup& gr = scan_.groups[ g ];
	if( gr.pick >= 0 && gr.pick < (int)gr.cands.size() )
	{
		const FixtureDef* d = gr.cands[ gr.pick ].def;
		return gr.mode >= 0 && gr.mode < (int)d->modes.size() ? d->modes[ gr.mode ].Footprint() : 0;
	}
	return gr.ed.Footprint( 0 );
}
std::vector< std::string > App::ScanRowIssues( int row ) const
{
	std::vector< std::string > out;
	const ScanRow& r = scan_.res.rows[ row ];
	for( auto& w : r.warn ) out.push_back( Ls( w ) );
	if( r.address <= 0 ) return out;
	const int fp = std::max( 1, ScanRowFootprint( row ) );
	char b[ 160 ];
	if( r.address + fp - 1 > 512 ) out.push_back( L( "Reicht über Kanal 512" ) );
	const int g = scan_.rowGroup[ row ];
	const int planFp = g >= 0 ? scan_.groups[ g ].footprint : 0;
	if( planFp > 0 && planFp != fp ) { snprintf( b, sizeof( b ), L( "Plan: %d Kanäle, Lampentyp: %d" ), planFp, fp ); out.push_back( b ); }
	for( int o = 0; o < (int)scan_.res.rows.size(); ++o )
	{
		if( o == row || !scan_.rowOn[ o ] ) continue;
		const ScanRow& q = scan_.res.rows[ o ];
		if( q.id > 0 && q.id == r.id ) { snprintf( b, sizeof( b ), L( "Nr. %d doppelt" ), r.id ); out.push_back( b ); }
		if( q.address <= 0 || q.universe != r.universe ) continue;
		const int qf = std::max( 1, ScanRowFootprint( o ) );
		if( r.address < q.address + qf && q.address < r.address + fp )
		{
			snprintf( b, sizeof( b ), L( "Überschneidet Nr. %d (%d.%03d)" ), q.id, q.universe, q.address );
			out.push_back( b );
		}
	}
	if( !scan_.newShow )
		for( auto& f : show.fixtures )
			if( f.universe == r.universe && f.def )
			{
				const Mode* m = f.M();
				const int ff  = m ? std::max( 1, m->Footprint() ) : 1;
				if( r.address < f.address + ff && f.address < r.address + fp )
				{
					snprintf( b, sizeof( b ), L( "Belegt von \"%s\" in der Show" ), f.name.c_str() );
					out.push_back( b );
				}
			}
	return out;
}

//---------------------------------------------------------------- apply
int App::ScanApply()
{
	if( !scan_.have ) return -1;
	std::lock_guard< std::recursive_mutex > engineGuard( engineLock_ );
	//1 lamp types: library types as picked, new ones into library\user
	std::vector< const FixtureDef* > defs( scan_.groups.size(), nullptr );
	std::vector< int > modes( scan_.groups.size(), 0 );
	for( int g = 0; g < (int)scan_.groups.size(); ++g )
	{
		ScanGroup& gr = scan_.groups[ g ];
		bool used     = false;
		for( int r : gr.rows ) used = used || scan_.rowOn[ r ];
		if( !used ) continue;
		if( gr.pick >= 0 && gr.pick < (int)gr.cands.size() )
		{
			defs[ g ]  = gr.cands[ gr.pick ].def;
			modes[ g ] = std::max( 0, gr.mode );
			continue;
		}
		EdFixture& ed = gr.ed;
		if( ed.manufacturer.empty() ) ed.manufacturer = "Patchplan";
		if( ed.name.empty() ) ed.name = gr.type.empty() ? "Lampe" : gr.type;
		const std::string mf = Slug( ed.manufacturer ), base = Slug( ed.name );
		std::string id = "user/" + mf + "/" + base;
		//the same type from an earlier import is used again when it has the same channels
		const Json ofl = BuildOfl( ed );
		for( int n = 2; lib.Find( id ); ++n )
		{
			const FixtureDef* d = lib.Find( id );
			std::string a, b;
			Json old;
			if( d && !d->source.empty() && ReadText( d->source, a ) && ParseJson( a, old ) && WriteJson( old[ "availableChannels" ], false ) == WriteJson( ofl[ "availableChannels" ], false ) &&
			    WriteJson( old[ "modes" ], false ) == WriteJson( ofl[ "modes" ], false ) )
				break;
			id = "user/" + mf + "/" + base + "-" + std::to_string( n );
		}
		if( !lib.Find( id ) && !RegisterEmbeddedFixture( id, ofl ) )
		{
			SetStatus( L( "Lampentyp konnte nicht angelegt werden: " ) + ed.name );
			return -1;
		}
		defs[ g ]  = lib.Find( id );
		modes[ g ] = 0;
	}
	//2 target
	if( scan_.newShow )
	{
		NewShow();
		show.trusses.clear();
		show.stage.width = 12;
		show.stage.depth = 8;
	}
	//MVR: lamps keep the place and direction of the file
	const bool filePos = scan_.source == 1 && scan_.usePos;
	auto placed        = [ & ]( int r ) { return filePos && scan_.res.rows[ r ].hasPos; };
	if( scan_.newShow && filePos )
	{
		//the stage grows with the rig
		float mx = 0, mz = 0;
		for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
			if( scan_.rowOn[ r ] && placed( r ) ) { mx = std::max( mx, fabsf( scan_.res.rows[ r ].pos.x ) ); mz = std::max( mz, fabsf( scan_.res.rows[ r ].pos.z ) ); }
		show.stage.width = Clamp( ceilf( mx * 2 + 1 ), 12.0f, 40.0f );
		show.stage.depth = Clamp( ceilf( mz * 2 + 1 ), 8.0f, 30.0f );
	}
	const StageCfg& st = show.stage;
	const float deckY  = st.deck ? st.deckHeight : 0.0f;
	const float halfW  = st.width * 0.5f - 0.6f;
	//3 lines for the automatic placement (new show): front truss, back truss, mid truss / back floor, front edge
	struct LineDef { V3 a, b; float rotX; bool truss; };
	const float ty = deckY + 5.2f;
	const LineDef lines[ 5 ] = {
		{ V3( -halfW, ty, st.depth * 0.5f + 0.6f ), V3( halfW, ty, st.depth * 0.5f + 0.6f ), 0, true },  //front truss (aimed at the stage)
		{ V3( -halfW, ty, -st.depth * 0.5f + 1.2f ), V3( halfW, ty, -st.depth * 0.5f + 1.2f ), 0, true },//back truss (back light)
		{ V3( -halfW, ty + 0.3f, 0.6f ), V3( halfW, ty + 0.3f, 0.6f ), 180, true },                       //mid truss (moving heads)
		{ V3( -halfW, deckY + 0.08f, -st.depth * 0.5f + 0.35f ), V3( halfW, deckY + 0.08f, -st.depth * 0.5f + 0.35f ), -12, false },//floor at the back wall
		{ V3( -halfW, deckY + 0.06f, st.depth * 0.5f - 0.3f ), V3( halfW, deckY + 0.06f, st.depth * 0.5f - 0.3f ), -25, false },   //front edge
	};
	//groups -> lines: hanging types alternate front / back, moving heads on the mid truss, floor types back wall / front edge
	std::vector< int > lineOf( scan_.groups.size(), 0 );
	int hang = 0, floorN = 0;
	for( int g = 0; g < (int)scan_.groups.size(); ++g )
	{
		if( !defs[ g ] ) continue;
		const int c = PlaceClass( defs[ g ], scan_.groups[ g ].pick < 0 ? &scan_.groups[ g ].ed : nullptr );
		if( c == 1 ) lineOf[ g ] = 3 + ( floorN++ % 2 );
		else if( c == 2 ) lineOf[ g ] = 2;
		else lineOf[ g ] = ( hang++ % 2 ) ? 1 : 0;
	}
	//rows per line, in plan order
	std::vector< std::vector< int > > onLine( 5 );
	for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
		if( scan_.rowOn[ r ] && scan_.rowGroup[ r ] >= 0 && defs[ scan_.rowGroup[ r ] ] && !placed( r ) ) onLine[ lineOf[ scan_.rowGroup[ r ] ] ].push_back( r );
	//MVR, new show: trusses where hanging lamps of the file form a line (same height, side by side or one behind the other)
	if( scan_.newShow && filePos )
	{
		std::vector< int > hangRows;
		for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
			if( scan_.rowOn[ r ] && scan_.rowGroup[ r ] >= 0 && defs[ scan_.rowGroup[ r ] ] && placed( r ) && scan_.res.rows[ r ].pos.y > deckY + 2.0f ) hangRows.push_back( r );
		std::vector< char > done( scan_.res.rows.size(), 0 );
		for( int axis = 0; axis < 2; ++axis )//0: along x (same y, z), 1: along z (same y, x)
		{
			std::map< std::pair< int, int >, std::vector< int > > lines;
			for( int r : hangRows )
			{
				const V3& p = scan_.res.rows[ r ].pos;
				if( !done[ r ] ) lines[ { (int)lroundf( p.y * 4 ), (int)lroundf( ( axis ? p.x : p.z ) * 4 ) } ].push_back( r );
			}
			for( auto& ln : lines )
			{
				if( ln.second.size() < 2 ) continue;
				float lo = 1e9f, hi = -1e9f, y = 0, o = 0;
				for( int r : ln.second )
				{
					const V3& p = scan_.res.rows[ r ].pos;
					lo = std::min( lo, axis ? p.z : p.x );
					hi = std::max( hi, axis ? p.z : p.x );
					y += p.y;
					o += axis ? p.x : p.z;
				}
				if( hi - lo < 0.4f ) continue;
				y /= ln.second.size();
				o /= ln.second.size();
				Truss t;
				t.a = axis ? V3( o, y + 0.165f, lo - 0.5f ) : V3( lo - 0.5f, y + 0.165f, o );
				t.b = axis ? V3( o, y + 0.165f, hi + 0.5f ) : V3( hi + 0.5f, y + 0.165f, o );
				show.trusses.push_back( t );
				for( int r : ln.second ) done[ r ] = 1;
			}
		}
	}
	if( scan_.newShow )
		for( int l = 0; l < 3; ++l )
			if( !onLine[ l ].empty() )
			{
				Truss t;
				t.a = V3( lines[ l ].a.x - 0.5f, lines[ l ].a.y + 0.165f, lines[ l ].a.z );
				t.b = V3( lines[ l ].b.x + 0.5f, lines[ l ].b.y + 0.165f, lines[ l ].b.z );
				show.trusses.push_back( t );
			}
	//names: the name of the plan, numbered when several lamps share it
	std::map< std::string, int > nameCount;
	for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
		if( scan_.rowOn[ r ] ) ++nameCount[ scan_.res.rows[ r ].name ];
	//4 lamps
	std::set< int > usedIds;
	if( !scan_.newShow )
		for( auto& f : show.fixtures ) usedIds.insert( f.id );
	std::vector< int > added;
	const V3 aim( 0, deckY + 1.3f, 0 );
	int parked = 0;
	auto addLamp = [ & ]( int r, const V3& pos, const V3& rot ) {
		const ScanRow& row  = scan_.res.rows[ r ];
		const int g         = scan_.rowGroup[ r ];
		const FixtureDef* d = defs[ g ];
		std::string name    = row.name.empty() ? d->name : row.name;
		FixtureInst* f      = AddFixture( d, modes[ g ], std::max( 1, row.universe ), std::max( 1, row.address ), pos, rot, name );
		if( !f ) return;
		if( row.id > 0 && !usedIds.count( row.id ) ) f->id = row.id;
		usedIds.insert( f->id );
		if( nameCount[ row.name ] > 1 || row.name.empty() ) f->name = name + " " + std::to_string( f->id );
		added.push_back( f->id );
	};
	for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
		if( scan_.rowOn[ r ] && scan_.rowGroup[ r ] >= 0 && defs[ scan_.rowGroup[ r ] ] && placed( r ) ) addLamp( r, scan_.res.rows[ r ].pos, scan_.res.rows[ r ].rot );
	const int nPlaced = (int)added.size();
	for( int l = 0; l < 5; ++l )
		for( int k = 0; k < (int)onLine[ l ].size(); ++k )
		{
			const int r        = onLine[ l ][ k ];
			const int n        = (int)onLine[ l ].size();
			V3 pos, rot;
			if( scan_.newShow )
			{
				const float t = n > 1 ? (float)k / ( n - 1 ) : 0.5f;
				pos           = lines[ l ].a + ( lines[ l ].b - lines[ l ].a ) * t;
				if( lines[ l ].truss && l != 2 )
				{
					const V3 dv = aim - pos;
					rot         = V3( atan2f( dv.z, dv.y ) / kDeg, 0, 0 );
				}
				else
					rot = V3( lines[ l ].rotX, 0, 0 );
			}
			else
			{
				//current show: set down in front of the stage, in rows, pointing at the stage
				pos = V3( -st.width * 0.5f + 0.4f + ( parked % 16 ) * 0.7f, 0.0f, st.depth * 0.5f + 1.5f + ( parked / 16 ) * 0.8f );
				rot = V3( -30, 0, 0 );
				++parked;
			}
			addLamp( r, pos, rot );
		}
	//plan order in the patch list
	std::stable_sort( show.fixtures.begin(), show.fixtures.end(), [ & ]( const FixtureInst& a, const FixtureInst& b ) {
		const bool na = std::find( added.begin(), added.end(), a.id ) != added.end(), nb = std::find( added.begin(), added.end(), b.id ) != added.end();
		if( na != nb ) return nb;//existing lamps stay first
		return na ? a.id < b.id : false;
	} );
	show.AutoMount();
	show.UpdateMounts();
	sel = added;
	show.dirty   = true;
	undoTouched_ = true;
	if( scan_.newShow ) { cam.target = V3( 0, deckY + 1.5f, 0 ); cam.yaw = 0; cam.pitch = 14; cam.dist = 17; }
	io.Apply();
	char b[ 200 ];
	if( nPlaced > 0 && !scan_.newShow ) snprintf( b, sizeof( b ), L( "Patchplan übernommen: %d Lampen an den Positionen der MVR-Datei" ), (int)added.size() );
	else snprintf( b, sizeof( b ), scan_.newShow ? L( "Patchplan übernommen: %d Lampen in einer neuen Show" ) : L( "Patchplan übernommen: %d Lampen vor der Bühne abgestellt" ), (int)added.size() );
	SetStatus( b );
	return (int)added.size();
}

//---------------------------------------------------------------- window
//top of the window for a patch list from a file: MVR (what was found, places) or CSV (columns)
void App::ScanFileSection()
{
	const float u = ImGui::GetFontSize() / 15.0f;
	ImGui::TextUnformatted( L( "1  Patchliste aus Datei" ) );
	ImGui::SameLine();
	ImGui::TextColored( kOk, "%s", FileName( scan_.file ).c_str() );
	ImGui::SameLine();
	if( ImGui::SmallButton( L( "Andere Datei..." ) ) )
	{
		const std::string p = PatchFileDialog();
		if( !p.empty() ) ScanOpenFile( p );
		return;
	}
	if( scan_.source == 1 )
	{
		const MvrInfo& m = scan_.mvr;
		ImGui::TextDisabled( L( "MVR: %d Lampen, %d GDTF-Lampentyp(en) aus der Datei in die Bibliothek übernommen" ), m.fixtures, m.gdtfLoaded );
		if( !m.provider.empty() ) { ImGui::SameLine(); ImGui::TextDisabled( "- %s", m.provider.c_str() ); }
		if( m.gdtfFailed > 0 ) ImGui::TextColored( kWarn, L( "%d GDTF-Datei(en) nicht lesbar - diese Lampentypen werden über den Namen zugeordnet" ), m.gdtfFailed );
		if( m.noAddress > 0 ) ImGui::TextColored( kWarn, L( "%d Lampe(n) ohne DMX-Adresse - abgewählt, bis du unten eine Adresse einträgst" ), m.noAddress );
		ImGui::Spacing();
		ImGui::TextUnformatted( L( "2  Positionen" ) );
		ImGui::SameLine();
		ImGui::BeginDisabled( !m.positions );
		ImGui::Checkbox( L( "Positionen und Ausrichtung aus der MVR-Datei übernehmen" ), &scan_.usePos );
		ImGui::EndDisabled();
		if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
			ImGui::SetTooltip( "%s", m.positions ? L( "An: jede Lampe steht dort, wo sie im Pult / Zeichenprogramm steht.\nIn einer neuen Show kommen Traversen dorthin, wo hängende Lampen eine Reihe bilden.\nAus: Lampen werden wie beim Foto-Import automatisch verteilt." )
			                                      : L( "Die Datei enthält keine Positionen (alle Lampen am Nullpunkt)." ) );
		return;
	}
	//CSV: what is in which column
	CsvTable& t = scan_.csv;
	bool remap  = false;
	ImGui::Spacing();
	ImGui::TextUnformatted( L( "2  Spalten zuordnen" ) );
	ImGui::SameLine();
	ImGui::TextDisabled( "%s", L( "(über jeder Spalte wählen, was darin steht - die Lampen unten ändern sich sofort)" ) );
	static const char kDelims[] = { ';', ',', '\t', '|' };
	int d = 0;
	for( int i = 0; i < 4; ++i )
		if( kDelims[ i ] == t.delim ) d = i;
	ImGui::SetNextItemWidth( 130 * u );
	if( ImGui::Combo( L( "Trennzeichen" ), &d, L( "Semikolon ;\0Komma ,\0Tabulator\0Strich |\0" ) ) )
	{
		t.delim = kDelims[ d ];
		PatchCsvSplit( t );
		PatchCsvGuess( t );
		remap = true;
	}
	ImGui::SameLine();
	int h = t.header + 1;
	ImGui::SetNextItemWidth( 90 * u );
	if( ImGui::InputInt( L( "Kopfzeile (0 = keine)" ), &h ) )
	{
		t.header = Clamp( h, 0, std::max( 0, (int)t.rows.size() - 1 ) ) - 1;
		remap    = true;
	}
	if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "Zeile mit den Spaltennamen. Alles darüber (Titel, Datum) wird übersprungen, die Lampen beginnen darunter." ) );
	ImGui::SameLine();
	ImGui::TextDisabled( "%s", t.encoding.c_str() );
	const int n     = t.Columns();
	const int shown = std::min( (int)t.rows.size(), std::max( 5, t.header + 4 ) );
	const float th  = ImGui::GetFrameHeightWithSpacing() + ( shown + 0.5f ) * ImGui::GetTextLineHeightWithSpacing() + 16 * u;
	if( n > 0 && ImGui::BeginTable( "##csvcols", n, ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit, ImVec2( 0, th ) ) )
	{
		for( int k = 0; k < n; ++k ) ImGui::TableSetupColumn( "", ImGuiTableColumnFlags_WidthFixed, 140 * u );
		ImGui::TableNextRow();
		for( int k = 0; k < n; ++k )
		{
			ImGui::TableSetColumnIndex( k );
			ImGui::PushID( k );
			ImGui::SetNextItemWidth( -1 );
			const bool set = t.cols[ k ] != CsvCol::Ignore;
			if( set ) ImGui::PushStyleColor( ImGuiCol_Text, kOk );
			const bool opened = ImGui::BeginCombo( "##col", Ls( PatchCsvColName( t.cols[ k ] ) ) );
			if( set ) ImGui::PopStyleColor();
			if( opened )
			{
				for( int c = 0; c < (int)CsvCol::Count; ++c )
					if( ImGui::Selectable( Ls( PatchCsvColName( (CsvCol)c ) ), (int)t.cols[ k ] == c ) )
					{
						//every kind of column once
						if( c != (int)CsvCol::Ignore )
							for( auto& o : t.cols )
								if( (int)o == c ) o = CsvCol::Ignore;
						t.cols[ k ] = (CsvCol)c;
						remap       = true;
					}
				ImGui::EndCombo();
			}
			ImGui::PopID();
		}
		for( int r = 0; r < shown; ++r )
		{
			ImGui::TableNextRow();
			for( int k = 0; k < n; ++k )
			{
				ImGui::TableSetColumnIndex( k );
				const std::string& c = t.rows[ r ][ k ];
				if( r < t.header ) ImGui::TextDisabled( "%s", c.c_str() );
				else if( r == t.header ) ImGui::TextColored( kNew, "%s", c.c_str() );
				else ImGui::TextUnformatted( c.c_str() );
			}
		}
		ImGui::EndTable();
	}
	if( remap ) ScanCsvRemap();
	if( scan_.res.rows.empty() ) ImGui::TextColored( kWarn, "%s", L( "Noch keine Lampen: bitte mindestens die Spalte mit der Adresse oder dem Lampentyp zuordnen." ) );
}
void App::ScanWindow()
{
	ScanPoll();
	if( !scan_.open ) return;
	const float u = ImGui::GetFontSize() / 15.0f;
	const ImVec2 vs = ImGui::GetMainViewport()->Size;
	ImGui::SetNextWindowSize( ImVec2( std::min( 1120 * u, vs.x * 0.94f ), std::min( 780 * u, vs.y * 0.92f ) ), ImGuiCond_Appearing );
	ImGui::SetNextWindowPos( ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2( 0.5f, 0.5f ) );
	bool open = true;
	if( !ImGui::Begin( L( "Patchplan importieren" ), &open, ImGuiWindowFlags_NoCollapse ) )
	{
		ImGui::End();
		if( !open ) ScanClose();
		return;
	}
	const bool busy = scan_.state == 1 || scan_.state == 3;
	if( scan_.source != 0 )
		ScanFileSection();//MVR / CSV: the file instead of images + recognition
	else
	{
		//---- 1 images
		ImGui::TextUnformatted( L( "1  Bilder des Patchplans" ) );
		ImGui::SameLine();
		ImGui::TextDisabled( "%s", L( "(Screenshots, Fotos vom Pult oder von Papier - auch mehrere Teile einer langen Liste)" ) );
		{
			const float th = 96 * u;
			ImGui::BeginChild( "##scanimgs", ImVec2( 0, th + 34 * u ), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar );
			int remove = -1;
			for( int i = 0; i < (int)scan_.imgs.size(); ++i )
			{
				const ScanImage& im = scan_.imgs[ i ];
				const float tw      = im.h > 0 ? th * im.w / im.h : th;
				ImGui::BeginGroup();
				if( scan_.tex[ i ] ) ImGui::Image( (ImTextureID)(intptr_t)scan_.tex[ i ], ImVec2( tw, th ) );
				if( ImGui::IsItemHovered() && scan_.tex[ i ] )
				{
					ImGui::BeginTooltip();
					const float mw = 900 * u, mh = mw * im.h / std::max( 1, im.w );
					ImGui::Image( (ImTextureID)(intptr_t)scan_.tex[ i ], ImVec2( mw, mh ) );
					ImGui::EndTooltip();
				}
				ImGui::PushID( i );
				char nm[ 64 ];
				snprintf( nm, sizeof( nm ), "%d  %.40s", i + 1, FileName( im.path ).c_str() );
				ImGui::TextDisabled( "%s", nm );
				ImGui::SameLine();
				ImGui::BeginDisabled( busy );
				if( ImGui::SmallButton( "x" ) ) remove = i;
				ImGui::EndDisabled();
				ImGui::PopID();
				ImGui::EndGroup();
				ImGui::SameLine();
			}
			ImGui::BeginDisabled( busy );
			if( ImGui::Button( L( "+ Bilder..." ), ImVec2( 110 * u, th ) ) )
			{
	#ifdef _WIN32
				std::vector< wchar_t > buf( 32768, 0 );
				OPENFILENAMEW of{};
				of.lStructSize = sizeof( of );
				of.hwndOwner   = (HWND)hwnd;
				of.lpstrFilter = LW( L"Bilder (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0Alle Dateien\0*.*\0" );
				of.lpstrFile   = buf.data();
				of.nMaxFile    = (DWORD)buf.size();
				of.Flags       = OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT;
				if( GetOpenFileNameW( &of ) )
				{
					//one file: full path; several: folder \0 name \0 name \0\0
					std::wstring first( buf.data() );
					const wchar_t* p = buf.data() + first.size() + 1;
					if( !*p ) ScanAddImage( Narrow( first ) );
					else
						for( ; *p; p += wcslen( p ) + 1 ) ScanAddImage( Narrow( first + L"\\" + p ) );
				}
	#else
				wchar_t buf[ 4096 ] = {};
				OPENFILENAMEW of{};
				of.lStructSize = sizeof( of );
				of.lpstrFilter = L"Bilder (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0";
				of.lpstrFile   = buf;
				of.nMaxFile    = 4096;
				of.Flags       = OFN_FILEMUSTEXIST;
				if( GetOpenFileNameW( &of ) ) ScanAddImage( Narrow( buf ) );
	#endif
			}
			if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "Bilder auswählen - oder einfach ins Fenster ziehen.\nPNG, JPG, BMP. Mehrere Teile einer Liste: alle hinzufügen, doppelte Zeilen werden zusammengeführt." ) );
			ImGui::EndDisabled();
			ImGui::EndChild();
			if( remove >= 0 ) ScanRemoveImage( remove );
		}
		//---- 2 recognition
		ImGui::Spacing();
		ImGui::TextUnformatted( L( "2  Erkennen" ) );
		{
			static int ocrCache = -1;//asked once (starts a thread)
			if( ocrCache < 0 ) ocrCache = ScanOcrAvailable() ? 1 : 0;
			const bool ocrOk = ocrCache == 1;
			int eng          = scanEngine_ < 0 ? ( scanKey_.empty() ? 0 : 1 ) : scanEngine_;
			if( eng == 0 && !ocrOk ) eng = 1;
			ImGui::BeginDisabled( busy );
			ImGui::BeginDisabled( !ocrOk );
			if( ImGui::RadioButton( L( "Windows-Texterkennung (offline, kostenlos)" ), eng == 0 ) ) { scanEngine_ = 0; SaveSettings(); }
			ImGui::EndDisabled();
			if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
				ImGui::SetTooltip( "%s", ocrOk ? L( "Läuft auf diesem Rechner, nichts verlässt den PC.\nSehr zuverlässig bei Screenshots, gut bei geraden Fotos.\nKanalbelegung unbekannter Lampen: Vorschlag nach Name und Kanalzahl." )
				                               : L( "Nicht verfügbar (nur Windows 10 / 11 mit installierter Sprache)." ) );
			ImGui::SameLine();
			if( ImGui::RadioButton( L( "Claude (KI, online)" ), eng == 1 ) ) { scanEngine_ = 1; SaveSettings(); }
			if( ImGui::IsItemHovered() )
				ImGui::SetTooltip( "%s", L( "Die Bilder werden an Claude (Anthropic) geschickt.\nAm zuverlässigsten bei schrägen Fotos, Spiegelungen und Handschrift,\nund Claude kennt die Kanalbelegung der meisten Lampen.\nBraucht einen eigenen API-Key (console.anthropic.com), kostet je Bild ein paar Cent." ) );
			ImGui::SameLine();
			static char keyBuf[ 200 ] = {};
			static bool keyInit       = false;
			if( !keyInit ) { snprintf( keyBuf, sizeof( keyBuf ), "%s", scanKey_.c_str() ); keyInit = true; }
			if( ImGui::SmallButton( scanKey_.empty() ? L( "API-Key eintragen..." ) : L( "API-Key..." ) ) ) ImGui::OpenPopup( "##scankey" );
			if( ImGui::BeginPopup( "##scankey" ) )
			{
				ImGui::TextUnformatted( L( "Claude-API-Key (console.anthropic.com > API Keys)" ) );
				ImGui::SetNextItemWidth( 420 * u );
				ImGui::InputText( "##key", keyBuf, sizeof( keyBuf ), ImGuiInputTextFlags_Password );
				static char modelBuf[ 64 ] = {};
				if( !modelBuf[ 0 ] ) snprintf( modelBuf, sizeof( modelBuf ), "%s", scanModel_.c_str() );
				ImGui::SetNextItemWidth( 220 * u );
				ImGui::InputText( L( "Modell##scan" ), modelBuf, sizeof( modelBuf ) );
				ImGui::TextDisabled( "%s", L( "Wird verschlüsselt in settings.json gespeichert (nur dieses Windows-Konto kann ihn lesen)." ) );
				if( ImGui::Button( L( "Speichern##scankey" ) ) )
				{
					scanKey_   = keyBuf;
					scanModel_ = modelBuf[ 0 ] ? modelBuf : "claude-sonnet-5-5";
					if( !scanKey_.empty() ) scanEngine_ = 1;
					SaveSettings();
					ImGui::CloseCurrentPopup();
				}
				ImGui::SameLine();
				if( ImGui::Button( L( "Key löschen##scankey" ) ) )
				{
					keyBuf[ 0 ] = 0;
					scanKey_.clear();
					scanEngine_ = -1;
					SaveSettings();
					ImGui::CloseCurrentPopup();
				}
				ImGui::EndPopup();
			}
			const bool needKey = eng == 1 && scanKey_.empty();
			ImGui::BeginDisabled( scan_.imgs.empty() || needKey );
			if( ImGui::Button( scan_.have ? L( "Neu erkennen" ) : L( "Erkennen" ), ImVec2( 140 * u, 0 ) ) ) ScanStart( eng );
			ImGui::EndDisabled();
			ImGui::EndDisabled();
			ImGui::SameLine();
			if( busy )
			{
				static const char* spin = "|/-\\";
				ImGui::Text( "%c  %s  %.0f s", spin[ (int)( Now() * 8 ) & 3 ], scan_.workMsg.c_str(), Now() - scan_.started );
			}
			else if( needKey )
				ImGui::TextColored( kWarn, "%s", L( "Für Claude zuerst einen API-Key eintragen." ) );
			else if( !scan_.err.empty() )
				ImGui::TextColored( kBad, "%s", scan_.err.c_str() );
			else if( scan_.have )
			{
				int on = 0;
				for( char c : scan_.rowOn ) on += c;
				ImGui::TextColored( kOk, L( "%d Lampen erkannt (%s)" ), (int)scan_.res.rows.size(), scan_.res.engine == "ai" ? "Claude" : L( "Texterkennung" ) );
				if( !scan_.res.log.empty() )
				{
					ImGui::SameLine();
					ImGui::TextDisabled( "(?)" );
					if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", scan_.res.log.c_str() );
				}
			}
		}
		if( !scan_.have )
		{
			ImGui::Spacing();
			ImGui::TextDisabled( "%s", L( "Bilder hinzufügen und \"Erkennen\" drücken. Danach siehst du jede gelesene Zeile und kannst sie vor der Übernahme prüfen." ) );
			ImGui::End();
			if( !open ) ScanClose();
			return;
		}
	}
	ImGui::BeginDisabled( busy );
	//---- 3 lamp types
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::TextUnformatted( L( "3  Lampentypen zuordnen" ) );
	ImGui::SameLine();
	ImGui::TextDisabled( "%s", L( "(grün = sicher in der Bibliothek gefunden, gelb = bitte prüfen, blau = wird als eigene Lampe angelegt)" ) );
	int askAi = 0;
	if( ImGui::BeginTable( "##scantypes", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp ) )
	{
		ImGui::TableSetupColumn( L( "Im Plan" ), ImGuiTableColumnFlags_WidthStretch, 1.1f );
		ImGui::TableSetupColumn( L( "Anz." ), ImGuiTableColumnFlags_WidthFixed, 40 * u );
		ImGui::TableSetupColumn( L( "Lampentyp in LightStage" ), ImGuiTableColumnFlags_WidthStretch, 1.6f );
		ImGui::TableSetupColumn( L( "Modus / Kanäle" ), ImGuiTableColumnFlags_WidthStretch, 1.6f );
		ImGui::TableSetupColumn( "", ImGuiTableColumnFlags_WidthFixed, 150 * u );
		ImGui::TableHeadersRow();
		for( int g = 0; g < (int)scan_.groups.size(); ++g )
		{
			ScanGroup& gr = scan_.groups[ g ];
			ImGui::PushID( g );
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			const bool lib0  = gr.pick >= 0;
			const float sc   = gr.Score();
			const ImVec4 col = !lib0 ? kNew : ( sc >= 0.86f ? kOk : kWarn );
			ImGui::TextColored( col, "%s", gr.type.c_str() );
			if( !gr.modeText.empty() ) { ImGui::SameLine(); ImGui::TextDisabled( "%s", gr.modeText.c_str() ); }
			ImGui::TableNextColumn();
			ImGui::Text( "%d", (int)gr.rows.size() );
			ImGui::TableNextColumn();
			{
				std::string cur = lib0 ? gr.cands[ gr.pick ].def->manufacturer + " " + gr.cands[ gr.pick ].def->name : std::string( L( "Neu: " ) ) + gr.ed.manufacturer + " " + gr.ed.name;
				ImGui::SetNextItemWidth( -1 );
				if( ImGui::BeginCombo( "##pick", cur.c_str() ) )
				{
					std::string nn = std::string( L( "Neue eigene Lampe: " ) ) + gr.ed.manufacturer + " " + gr.ed.name;
					if( ImGui::Selectable( nn.c_str(), !lib0 ) ) gr.pick = -1;
					for( int c = 0; c < (int)gr.cands.size(); ++c )
					{
						char l[ 256 ];
						snprintf( l, sizeof( l ), "%s %s  (%.0f %%)##c%d", gr.cands[ c ].def->manufacturer.c_str(), gr.cands[ c ].def->name.c_str(), gr.cands[ c ].score * 100, c );
						if( ImGui::Selectable( l, gr.pick == c ) ) { gr.pick = c; gr.mode = gr.cands[ c ].mode; }
					}
					ImGui::Separator();
					if( ImGui::Selectable( L( "In der Bibliothek suchen..." ) ) ) { scan_.libFor = g; snprintf( scan_.libSearch, sizeof( scan_.libSearch ), "%s", gr.type.c_str() ); }
					ImGui::EndCombo();
				}
			}
			ImGui::TableNextColumn();
			if( lib0 )
			{
				const FixtureDef* d = gr.cands[ gr.pick ].def;
				char l[ 160 ];
				const int m = Clamp( gr.mode, 0, (int)d->modes.size() - 1 );
				snprintf( l, sizeof( l ), "%s (%d)", d->modes[ m ].name.c_str(), d->modes[ m ].Footprint() );
				ImGui::SetNextItemWidth( -1 );
				if( ImGui::BeginCombo( "##mode", l ) )
				{
					for( int k = 0; k < (int)d->modes.size(); ++k )
					{
						snprintf( l, sizeof( l ), L( "%s (%d Kanäle)##m%d" ), d->modes[ k ].name.c_str(), d->modes[ k ].Footprint(), k );
						if( ImGui::Selectable( l, k == m ) ) gr.mode = k;
					}
					ImGui::EndCombo();
				}
			}
			else
			{
				std::string sum = ScanEdSummary( gr.ed );
				char l[ 64 ];
				snprintf( l, sizeof( l ), L( "%d Kanäle" ), gr.ed.Footprint( 0 ) );
				ImGui::TextColored( kNew, "%s", l );
				ImGui::SameLine();
				ImGui::TextDisabled( "%s", Ls( gr.edSource ) );
				ImGui::TextWrapped( "%s", sum.c_str() );
			}
			ImGui::TableNextColumn();
			if( !lib0 )
			{
				if( ImGui::SmallButton( L( "Kanäle bearbeiten" ) ) ) scan_.editGroup = scan_.editGroup == g ? -1 : g;
				if( !scanKey_.empty() && !gr.fromHint )
				{
					ImGui::SameLine();
					if( ImGui::SmallButton( L( "KI fragen" ) ) ) askAi = g + 1;
					if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "Kanalbelegung dieser Lampe von Claude vorschlagen lassen (nur Text, kein Bild)." ) );
				}
			}
			ImGui::PopID();
			//editor for the new lamp type
			if( !lib0 && scan_.editGroup == g )
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TableNextColumn();
				ImGui::TableNextColumn();
				ImGui::PushID( 1000 + g );
				EdFixture& ed = gr.ed;
				char mf[ 96 ], nm[ 96 ];
				snprintf( mf, sizeof( mf ), "%s", ed.manufacturer.c_str() );
				snprintf( nm, sizeof( nm ), "%s", ed.name.c_str() );
				ImGui::SetNextItemWidth( -80 * u );
				if( ImGui::InputText( L( "Hersteller##ed" ), mf, sizeof( mf ) ) ) ed.manufacturer = mf;
				ImGui::SetNextItemWidth( -80 * u );
				if( ImGui::InputText( L( "Modell##ed" ), nm, sizeof( nm ) ) ) ed.name = nm;
				ImGui::SetNextItemWidth( -80 * u );
				ImGui::Combo( L( "Art##ed" ), &ed.category, []( void*, int i ) { return Ls( kEdCategories[ i ] ); }, nullptr, 10 );
				ImGui::SetNextItemWidth( -80 * u );
				if( ImGui::DragFloat( L( "Abstrahlwinkel##ed" ), &ed.beamMin, 0.5f, 2, 120, "%.0f°" ) ) ed.beamMax = ed.beamMin;
				ImGui::TableNextColumn();
				EdMode& md = ed.modes[ 0 ];
				int del = -1, up = -1;
				for( int k = 0; k < (int)md.ch.size(); ++k )
				{
					ImGui::PushID( k );
					EdChannel& c = ed.pool[ md.ch[ k ] ];
					ImGui::Text( "%2d", k + 1 );
					ImGui::SameLine();
					int t = (int)c.type;
					ImGui::SetNextItemWidth( 170 * u );
					if( ImGui::Combo( "##t", &t, []( void*, int i ) { return EdTypeName( (EdType)i ); }, nullptr, (int)EdType::Count ) )
					{
						c      = MakeChannel( (EdType)t );
						c.name = UniqueChannelName( ed, EdTypeName( (EdType)t ) );
					}
					ImGui::SameLine();
					if( ImGui::SmallButton( "^" ) && k > 0 ) up = k;
					ImGui::SameLine();
					if( ImGui::SmallButton( "x" ) ) del = k;
					ImGui::PopID();
				}
				if( up > 0 ) std::swap( md.ch[ up ], md.ch[ up - 1 ] );
				if( del >= 0 ) md.ch.erase( md.ch.begin() + del );//the pool entry stays unused (BuildOfl only writes used ones)
				if( ImGui::SmallButton( L( "+ Kanal" ) ) )
				{
					ed.pool.push_back( MakeChannel( EdType::Generic, UniqueChannelName( ed, EdTypeName( EdType::Generic ) ) ) );
					md.ch.push_back( (int)ed.pool.size() - 1 );
				}
				ImGui::SameLine();
				int px = ed.pixels;
				ImGui::SetNextItemWidth( 70 * u );
				if( ImGui::InputInt( L( "Pixel (je R G B)##ed" ), &px ) )
				{
					ed.pixels = Clamp( px, 0, 128 );
					if( ed.pixels > 0 && ed.pixelChannels.empty() ) ed.pixelChannels = { EdType::Red, EdType::Green, EdType::Blue };
					md.pixels = ed.pixels > 0;
				}
				if( ed.pixels > 0 )
				{
					int pc = ed.pixelChannels.size() == 4 ? ( ed.pixelChannels[ 3 ] == EdType::Amber ? 2 : 1 ) : 0;
					ImGui::SameLine();
					ImGui::SetNextItemWidth( 90 * u );
					if( ImGui::Combo( "##pc", &pc, "R G B\0R G B W\0R G B A\0" ) )
					{
						ed.pixelChannels = { EdType::Red, EdType::Green, EdType::Blue };
						if( pc == 1 ) ed.pixelChannels.push_back( EdType::White );
						if( pc == 2 ) ed.pixelChannels.push_back( EdType::Amber );
					}
				}
				ImGui::TextDisabled( L( "= %d Kanäle (Plan: %s)" ), ed.Footprint( 0 ), gr.footprint > 0 ? std::to_string( gr.footprint ).c_str() : gr.footprint < 0 ? ( "<= " + std::to_string( -gr.footprint ) ).c_str() : "?" );
				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}
	if( askAi > 0 && scan_.state == 0 )
	{
		//text-only question for the channel layout of one lamp type
		ScanGroup& gr = scan_.groups[ askAi - 1 ];
		ScanTypeHint h;
		h.type      = gr.type;
		h.model     = gr.modeText;
		h.footprint = gr.footprint > 0 ? gr.footprint : 0;
		scan_.layoutsIn = { h };
		scan_.layoutsOut.clear();
		scan_.err.clear();
		scan_.pendingErr.clear();
		scan_.workMsg = L( "Claude sucht die Kanalbelegung..." );
		scan_.started = Now();
		scan_.state   = 3;
		ScanAiCfg cfg;
		cfg.key   = scanKey_;
		cfg.model = scanModel_;
		if( scan_.worker.joinable() ) scan_.worker.join();
		scan_.worker = std::thread( [ this, cfg ]() {
			std::string e;
			std::vector< ScanTypeHint > out;
			if( !ScanAiLayouts( scan_.layoutsIn, cfg, out, &e ) ) scan_.pendingErr = e;
			scan_.layoutsOut = std::move( out );
			scan_.state      = 4;
		} );
	}
	//library picker
	if( scan_.libFor >= 0 ) ImGui::OpenPopup( "##scanlib" );
	if( ImGui::BeginPopup( "##scanlib" ) )
	{
		ImGui::TextUnformatted( L( "Lampentyp aus der Bibliothek" ) );
		ImGui::SetNextItemWidth( 380 * u );
		if( ImGui::IsWindowAppearing() ) ImGui::SetKeyboardFocusHere();
		ImGui::InputText( "##q", scan_.libSearch, sizeof( scan_.libSearch ) );
		ImGui::BeginChild( "##libl", ImVec2( 520 * u, 300 * u ), ImGuiChildFlags_Borders );
		std::vector< ScanCand > found = scan_.libFor < (int)scan_.groups.size() ? ScanFindTypes( lib, scan_.libSearch, scan_.groups[ scan_.libFor ].modeText, scan_.groups[ scan_.libFor ].footprint, 60 ) : std::vector< ScanCand >();
		for( auto& c : found )
		{
			char l[ 256 ];
			snprintf( l, sizeof( l ), "%s %s##%s", c.def->manufacturer.c_str(), c.def->name.c_str(), c.def->id.c_str() );
			if( ImGui::Selectable( l ) )
			{
				ScanGroup& gr = scan_.groups[ scan_.libFor ];
				gr.cands.insert( gr.cands.begin(), c );
				gr.cands[ 0 ].score = std::max( c.score, 0.99f );//chosen by hand
				gr.pick = 0;
				gr.mode = c.mode;
				scan_.libFor = -1;
				ImGui::CloseCurrentPopup();
			}
		}
		ImGui::EndChild();
		ImGui::EndPopup();
	}
	else
		scan_.libFor = -1;
	//---- 4 lamps
	ImGui::Spacing();
	ImGui::Separator();
	int on = 0, issues = 0;
	for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
		if( scan_.rowOn[ r ] ) { ++on; if( !ScanRowIssues( r ).empty() ) ++issues; }
	ImGui::TextUnformatted( L( "4  Lampen prüfen" ) );
	ImGui::SameLine();
	ImGui::TextDisabled( "%s", scan_.source != 0 ? L( "(Werte direkt änderbar.)" ) : L( "(Maus über eine Zeile: Stelle im Bild. Werte direkt änderbar.)" ) );
	const float footH = 70 * u;
	if( ImGui::BeginTable( "##scanrows", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2( 0, std::max( 120 * u, ImGui::GetContentRegionAvail().y - footH ) ) ) )
	{
		ImGui::TableSetupScrollFreeze( 0, 1 );
		ImGui::TableSetupColumn( "", ImGuiTableColumnFlags_WidthFixed, 24 * u );
		ImGui::TableSetupColumn( L( "Nr.##scan" ), ImGuiTableColumnFlags_WidthFixed, 60 * u );
		ImGui::TableSetupColumn( L( "Typ" ), ImGuiTableColumnFlags_WidthStretch, 1.3f );
		ImGui::TableSetupColumn( L( "Name" ), ImGuiTableColumnFlags_WidthStretch, 1.0f );
		ImGui::TableSetupColumn( "Universe", ImGuiTableColumnFlags_WidthFixed, 70 * u );
		ImGui::TableSetupColumn( L( "Adresse" ), ImGuiTableColumnFlags_WidthFixed, 80 * u );
		ImGui::TableSetupColumn( L( "Kanäle" ), ImGuiTableColumnFlags_WidthFixed, 60 * u );
		ImGui::TableSetupColumn( L( "Hinweis" ), ImGuiTableColumnFlags_WidthStretch, 1.4f );
		ImGui::TableHeadersRow();
		for( int r = 0; r < (int)scan_.res.rows.size(); ++r )
		{
			ScanRow& row = scan_.res.rows[ r ];
			ImGui::PushID( r );
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			bool b = scan_.rowOn[ r ] != 0;
			if( ImGui::Checkbox( "##on", &b ) ) scan_.rowOn[ r ] = b;
			const bool hov0 = ImGui::IsItemHovered();
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth( -1 );
			ImGui::InputInt( "##id", &row.id, 0 );
			row.id = std::max( 0, row.id );
			ImGui::TableNextColumn();
			const int g = scan_.rowGroup[ r ];
			ImGui::TextUnformatted( row.type.c_str() );
			bool hov = hov0 || ImGui::IsItemHovered();
			ImGui::TableNextColumn();
			char nm[ 128 ];
			snprintf( nm, sizeof( nm ), "%s", row.name.c_str() );
			ImGui::SetNextItemWidth( -1 );
			if( ImGui::InputText( "##nm", nm, sizeof( nm ) ) ) row.name = nm;
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth( -1 );
			if( ImGui::InputInt( "##u", &row.universe, 0 ) ) row.universe = Clamp( row.universe, 1, 32767 );
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth( -1 );
			if( ImGui::InputInt( "##a", &row.address, 0 ) ) row.address = Clamp( row.address, 1, 512 );
			ImGui::TableNextColumn();
			const int fp = ScanRowFootprint( r );
			ImGui::Text( "%d", fp );
			ImGui::TableNextColumn();
			std::vector< std::string > is = scan_.rowOn[ r ] ? ScanRowIssues( r ) : std::vector< std::string >();
			if( is.empty() ) ImGui::TextColored( scan_.rowOn[ r ] ? kOk : ImVec4( 0.5f, 0.5f, 0.5f, 1 ), "%s", scan_.rowOn[ r ] ? "ok" : L( "wird nicht übernommen" ) );
			else
			{
				std::string all;
				for( auto& s : is ) all += ( all.empty() ? "" : " · " ) + s;
				ImGui::TextColored( all.find( L( "Überschneidet" ) ) != std::string::npos || all.find( L( "Belegt" ) ) != std::string::npos || all.find( "512" ) != std::string::npos ? kBad : kWarn, "%s", all.c_str() );
			}
			hov = hov || ImGui::IsItemHovered() || ( ImGui::TableGetHoveredRow() == ImGui::TableGetRowIndex() );
			//the place of this row in its image
			if( hov && row.img >= 0 && row.img < (int)scan_.imgs.size() && scan_.tex[ row.img ] && scan_.res.engine == "ocr" )
			{
				const ScanImage& im = scan_.imgs[ row.img ];
				const float band    = std::min( (float)im.h, std::max( 160.0f, im.h * 0.16f ) );
				float y0            = Clamp( row.y - band * 0.5f, 0.0f, std::max( 0.0f, im.h - band ) );
				ImGui::BeginTooltip();
				const float w = 820 * u, h = w * band / std::max( 1, im.w );
				ImVec2 p = ImGui::GetCursorScreenPos();
				ImGui::Image( (ImTextureID)(intptr_t)scan_.tex[ row.img ], ImVec2( w, h ), ImVec2( 0, y0 / im.h ), ImVec2( 1, ( y0 + band ) / im.h ) );
				const float ry = p.y + ( row.y - y0 ) / band * h;
				ImGui::GetWindowDrawList()->AddRect( ImVec2( p.x, ry - h * 0.09f ), ImVec2( p.x + w, ry + h * 0.09f ), IM_COL32( 255, 200, 60, 255 ), 3, 0, 2 );
				ImGui::TextDisabled( L( "Bild %d" ), row.img + 1 );
				ImGui::EndTooltip();
			}
			(void)g;
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	//---- 5 apply
	ImGui::TextUnformatted( L( "5  Übernehmen" ) );
	ImGui::SameLine();
	const bool filePos = scan_.source == 1 && scan_.usePos;
	if( ImGui::RadioButton( filePos ? L( "Neue Show (Lampen an den Positionen der MVR-Datei)" ) : L( "Neue Show (Bühne, Traversen, Lampen platziert)" ), scan_.newShow ) ) scan_.newShow = true;
	ImGui::SameLine();
	if( ImGui::RadioButton( filePos ? L( "In die aktuelle Show (an den Positionen der MVR-Datei)" ) : L( "In die aktuelle Show (vor der Bühne abgestellt)" ), !scan_.newShow ) ) scan_.newShow = false;
	char lb[ 96 ];
	snprintf( lb, sizeof( lb ), L( "Patch übernehmen (%d Lampen)" ), on );
	ImGui::BeginDisabled( on == 0 );
	if( ImGui::Button( lb, ImVec2( 220 * u, 0 ) ) )
	{
		if( !scan_.newShow || ConfirmClose() )
			if( ScanApply() >= 0 ) { ImGui::EndDisabled(); ImGui::EndDisabled(); ImGui::End(); ScanClose(); return; }
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if( issues ) ImGui::TextColored( kWarn, L( "%d Zeilen mit Hinweisen - bitte prüfen (Übernahme trotzdem möglich)" ), issues );
	else ImGui::TextColored( kOk, "%s", L( "Keine Konflikte gefunden" ) );
	ImGui::EndDisabled();
	ImGui::End();
	if( !open ) ScanClose();
}
}//namespace ls
