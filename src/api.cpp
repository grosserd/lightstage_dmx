// 2.3 control API: command table, argument checks, undo wrapping (see api.h, PLAN_KI_API.md)
#ifdef _WIN32
#include <windows.h>
#else
#include "platform/win32_compat.h"
#endif
#include "api.h"
#include "app.h"
#include "../third_party/stb_image_write.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <ctime>
#include <map>
#include <random>

namespace ls
{
namespace
{
//---------------------------------------------------------------- helpers
[[noreturn]] void Fail( const std::string& code, const std::string& msg ) { throw ApiError{ code, msg }; }

double R3( double v ) { return std::round( v * 1000.0 ) / 1000.0; }
Json Vec( const V3& v )
{
	Json a = Json::Arr();
	a.Push( R3( v.x ) );
	a.Push( R3( v.y ) );
	a.Push( R3( v.z ) );
	return a;
}

//argument readers: wrong type / missing required value -> bad_args
const Json* Arg( const Json& args, const char* k, bool required )
{
	const Json* j = args.Find( k );
	if( j && j->IsNull() ) j = nullptr;
	if( !j && required ) Fail( "bad_args", std::string( "missing argument '" ) + k + "'" );
	return j;
}
int ArgInt( const Json& args, const char* k, bool required, int def = 0 )
{
	const Json* j = Arg( args, k, required );
	if( !j ) return def;
	if( !j->IsNum() || std::floor( j->n ) != j->n ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be an integer" );
	return (int)j->n;
}
std::string ArgStr( const Json& args, const char* k, bool required, const std::string& def = "" )
{
	const Json* j = Arg( args, k, required );
	if( !j ) return def;
	if( !j->IsStr() ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be a string" );
	return j->s;
}
std::vector< std::string > ArgStrList( const Json& args, const char* k )
{
	std::vector< std::string > r;
	const Json* j = Arg( args, k, false );
	if( !j ) return r;
	if( !j->IsArr() ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be an array of strings" );
	for( auto& e : j->a )
	{
		if( !e.IsStr() ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be an array of strings" );
		r.push_back( e.s );
	}
	return r;
}
double ArgNum( const Json& args, const char* k, bool required, double def, double lo, double hi )
{
	const Json* j = Arg( args, k, required );
	if( !j ) return def;
	if( !j->IsNum() || !std::isfinite( j->n ) ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be a number" );
	if( j->n < lo || j->n > hi ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be between " + std::to_string( lo ) + " and " + std::to_string( hi ) );
	return j->n;
}
bool ArgBool( const Json& args, const char* k, bool def )
{
	const Json* j = Arg( args, k, false );
	if( !j ) return def;
	if( j->type != Json::Bool ) Fail( "bad_args", std::string( "argument '" ) + k + "' must be true or false" );
	return j->b;
}
//[x, y, z] in metres / degrees, |value| <= lim
V3 ToVec( const Json& j, const std::string& what, float lim = 200 )
{
	if( !j.IsArr() || j.a.size() != 3 ) Fail( "bad_args", what + " must be [x, y, z]" );
	float v[ 3 ];
	for( int i = 0; i < 3; ++i )
	{
		if( !j.a[ i ].IsNum() || !std::isfinite( j.a[ i ].n ) || fabs( j.a[ i ].n ) > lim ) Fail( "bad_args", what + " must be [x, y, z] with numbers up to " + std::to_string( (int)lim ) );
		v[ i ] = (float)j.a[ i ].n;
	}
	return V3( v[ 0 ], v[ 1 ], v[ 2 ] );
}
bool ArgVec( const Json& args, const char* k, bool required, V3& out, float lim = 200 )
{
	const Json* j = Arg( args, k, required );
	if( !j ) return false;
	out = ToVec( *j, std::string( "argument '" ) + k + "'", lim );
	return true;
}
//"ids": [1, 2, 3] or "id": 4 -> existing fixture ids (unknown id -> not_found)
std::vector< int > ArgIds( Show& s, const Json& args )
{
	std::vector< int > ids;
	if( const Json* one = Arg( args, "id", false ) )
	{
		if( !one->IsNum() ) Fail( "bad_args", "argument 'id' must be an integer" );
		ids.push_back( one->I() );
	}
	if( const Json* many = Arg( args, "ids", false ) )
	{
		if( !many->IsArr() ) Fail( "bad_args", "argument 'ids' must be an array of fixture ids" );
		for( auto& e : many->a )
		{
			if( !e.IsNum() ) Fail( "bad_args", "argument 'ids' must be an array of fixture ids" );
			if( std::find( ids.begin(), ids.end(), e.I() ) == ids.end() ) ids.push_back( e.I() );
		}
	}
	if( ids.empty() ) Fail( "bad_args", "give 'id' or 'ids'" );
	for( int id : ids )
		if( !s.FindFixture( id ) ) Fail( "not_found", "no fixture with id " + std::to_string( id ) );
	return ids;
}
std::string Fmt( const char* fmt, ... )
{
	char b[ 256 ];
	va_list a;
	va_start( a, fmt );
	vsnprintf( b, sizeof( b ), fmt, a );
	va_end( a );
	return b;
}

//attribute names: "warm_white" out; in also "Warm White", "warmwhite" (like OSC)
std::string AttrKey( Attr a )
{
	std::string r;
	for( char c : ToLower( AttrName( a ) ) )
	{
		if( ( c >= 'a' && c <= 'z' ) || ( c >= '0' && c <= '9' ) ) r += c;
		else if( !r.empty() && r.back() != '_' ) r += '_';
	}
	return r;
}

//JSON Schema helpers for the command table
Json Prop( const char* type, const char* desc )
{
	Json p = Json::Obj();
	p.Set( "type", type );
	p.Set( "description", desc );
	return p;
}
Json Schema( std::initializer_list< std::pair< const char*, Json > > props, std::initializer_list< const char* > required = {} )
{
	Json s = Json::Obj();
	s.Set( "type", "object" );
	Json p = Json::Obj();
	for( auto& kv : props ) p.Set( kv.first, kv.second );
	s.Set( "properties", p );
	if( required.size() )
	{
		Json r = Json::Arr();
		for( auto* k : required ) r.Push( k );
		s.Set( "required", r );
	}
	s.Set( "additionalProperties", false );
	return s;
}
Json ModeProp( const char* desc )
{
	Json p = Json::Obj();
	Json ty = Json::Arr();
	ty.Push( "string" );
	ty.Push( "integer" );
	p.Set( "type", ty );
	p.Set( "description", desc );
	return p;
}
Json StrArray( const char* desc )
{
	Json p = Prop( "array", desc );
	Json it = Json::Obj();
	it.Set( "type", "string" );
	p.Set( "items", it );
	return p;
}

std::string MountText( const FixtureInst& f )
{
	if( f.mount == MountType::Truss ) return "truss " + std::to_string( f.mountIdx );
	if( f.mount == MountType::Stand ) return "stand " + std::to_string( f.mountIdx );
	return "free";
}
std::string DefTitle( const FixtureDef* d )
{
	if( !d ) return "";
	return d->manufacturer.empty() ? d->name : d->manufacturer + " " + d->name;
}
Json IdList( const std::vector< int >& v )
{
	Json a = Json::Arr();
	for( int i : v ) a.Push( i );
	return a;
}

//---------------------------------------------------------------- show.get
bool Want( const std::vector< std::string >& parts, const char* p )
{
	return parts.empty() || std::find( parts.begin(), parts.end(), p ) != parts.end();
}

Json ShowGet( ApiCtx& c, const Json& args )
{
	static const char* kParts[] = { "universes", "fixtures", "trusses", "stands", "groups", "palettes", "snapshots", "cues" };
	const auto parts = ArgStrList( args, "parts" );
	for( auto& p : parts )
		if( std::find_if( std::begin( kParts ), std::end( kParts ), [ & ]( const char* k ) { return p == k; } ) == std::end( kParts ) )
			Fail( "bad_args", "unknown part '" + p + "'" );
	Show& s = c.app.show;
	Json r  = Json::Obj();
	r.Set( "name", s.path.empty() ? std::string( "(unnamed)" ) : FileStem( s.path ) );
	r.Set( "file", s.path );
	r.Set( "unsaved", s.dirty );
	r.Set( "master", R3( s.master ) );
	if( Want( parts, "universes" ) )
	{
		Json a = Json::Arr();
		for( auto& u : s.universes )
		{
			Json j = Json::Obj();
			j.Set( "num", u.num );
			j.Set( "name", u.name );
			a.Push( j );
		}
		r.Set( "universes", a );
	}
	if( Want( parts, "fixtures" ) )
	{
		Json a = Json::Arr();
		for( auto& f : s.fixtures )
		{
			Json j = Json::Obj();
			j.Set( "id", f.id );
			j.Set( "name", f.name );
			j.Set( "defId", f.defId );
			j.Set( "type", DefTitle( f.def ) );
			const Mode* m = f.M();
			j.Set( "mode", m ? m->name : std::string() );
			j.Set( "channels", f.Footprint() );
			j.Set( "universe", f.universe );
			j.Set( "address", f.address );
			j.Set( "pos", Vec( f.pos ) );
			j.Set( "rot", Vec( f.rot ) );
			j.Set( "mount", MountText( f ) );
			a.Push( j );
		}
		r.Set( "fixtures", a );
	}
	if( Want( parts, "trusses" ) )
	{
		Json a = Json::Arr();
		for( size_t i = 0; i < s.trusses.size(); ++i )
		{
			auto& t = s.trusses[ i ];
			Json j  = Json::Obj();
			j.Set( "index", (int)i );
			j.Set( "a", Vec( t.a ) );
			j.Set( "b", Vec( t.b ) );
			j.Set( "size", R3( t.size ) );
			a.Push( j );
		}
		r.Set( "trusses", a );
	}
	if( Want( parts, "stands" ) )
	{
		Json a = Json::Arr();
		for( size_t i = 0; i < s.stands.size(); ++i )
		{
			auto& t = s.stands[ i ];
			Json j  = Json::Obj();
			j.Set( "index", (int)i );
			j.Set( "pos", Vec( t.pos ) );
			j.Set( "height", R3( t.height ) );
			j.Set( "yaw", R3( t.yaw ) );
			j.Set( "bar", R3( t.bar ) );
			a.Push( j );
		}
		r.Set( "stands", a );
	}
	if( Want( parts, "groups" ) )
	{
		Json a = Json::Arr();
		for( size_t i = 0; i < s.groups.size(); ++i )
		{
			auto& g = s.groups[ i ];
			Json j  = Json::Obj();
			j.Set( "index", (int)i );
			j.Set( "name", g.name );
			j.Set( "fixtures", IdList( g.fixtures ) );
			j.Set( "kind", g.kind == 1 ? "color" : "attribute" );
			if( g.kind == 0 ) j.Set( "attr", AttrKey( g.attr ) );
			j.Set( "mode", g.Submaster() ? "submaster" : "programmer" );
			j.Set( "value", R3( g.value ) );
			a.Push( j );
		}
		r.Set( "groups", a );
	}
	if( Want( parts, "palettes" ) )
	{
		Json a = Json::Arr();
		for( auto& p : s.palettes )
		{
			Json j = Json::Obj();
			j.Set( "uid", p.uid );
			j.Set( "name", p.name );
			j.Set( "kind", p.kind == 1 ? "position" : "color" );
			a.Push( j );
		}
		r.Set( "palettes", a );
	}
	if( Want( parts, "snapshots" ) )
	{
		Json a = Json::Arr();
		for( auto& sn : s.snapshots )
		{
			Json j = Json::Obj();
			j.Set( "uid", sn.uid );
			j.Set( "name", sn.name );
			Json ids = Json::Arr();
			for( auto& f : sn.fix ) ids.Push( f.id );
			j.Set( "fixtures", ids );
			j.Set( "fade", R3( sn.fade ) );
			j.Set( "master", R3( sn.master ) );
			j.Set( "active", sn.active );
			a.Push( j );
		}
		r.Set( "snapshots", a );
	}
	if( Want( parts, "cues" ) )
	{
		static const char* kTrig[] = { "go", "follow", "timecode" };
		Json a = Json::Arr();
		for( size_t i = 0; i < s.cues.size(); ++i )
		{
			auto& q = s.cues[ i ];
			Json j  = Json::Obj();
			j.Set( "index", (int)i );
			j.Set( "name", q.name );
			j.Set( "snapshot", q.snap );
			j.Set( "trigger", kTrig[ Clamp( q.trigger, 0, 2 ) ] );
			if( q.fade >= 0 ) j.Set( "fade", R3( q.fade ) );
			if( q.trigger == 1 ) j.Set( "wait", R3( q.wait ) );
			if( q.trigger == 2 ) j.Set( "timecode", R3( q.tc ) );
			j.Set( "release", q.release );
			a.Push( j );
		}
		r.Set( "cues", a );
		r.Set( "currentCue", s.cueCur );
	}
	return r;
}

//---------------------------------------------------------------- fixture.get
Json FixtureGet( ApiCtx& c, const Json& args )
{
	Show& s          = c.app.show;
	const int id     = ArgInt( args, "id", true );
	FixtureInst* f   = s.FindFixture( id );
	if( !f ) Fail( "not_found", "no fixture with id " + std::to_string( id ) );
	Json r = Json::Obj();
	r.Set( "id", f->id );
	r.Set( "name", f->name );
	r.Set( "defId", f->defId );
	r.Set( "type", DefTitle( f->def ) );
	r.Set( "kind", f->def ? KindName( f->def->kind ) : "" );
	const Mode* m = f->M();
	r.Set( "mode", m ? m->name : std::string() );
	r.Set( "channels", f->Footprint() );
	r.Set( "heads", f->def ? f->def->Heads() : 1 );
	r.Set( "universe", f->universe );
	r.Set( "address", f->address );
	r.Set( "pos", Vec( f->pos ) );
	r.Set( "rot", Vec( f->rot ) );
	r.Set( "mount", MountText( *f ) );
	r.Set( "hasColor", s.HasColor( *f ) );
	r.Set( "hasKelvin", s.HasKelvin( *f ) );
	//attributes with the programmer value of their first channel (0..1, coarse byte)
	Json at = Json::Obj();
	std::vector< int > slots;
	for( int i = 1; i < (int)Attr::Count; ++i )
	{
		const Attr a = (Attr)i;
		if( a == Attr::Generic || !s.HasAttr( *f, a ) ) continue;
		s.AttrSlots( *f, a, -1, slots );
		at.Set( AttrKey( a ), slots.empty() ? 0.0 : R3( s.GetBase( *f, slots[ 0 ] ) / 255.0 ) );
	}
	r.Set( "attributes", at );
	return r;
}

//---------------------------------------------------------------- library
Json ModeList( const FixtureDef& d )
{
	Json a = Json::Arr();
	for( size_t i = 0; i < d.modes.size(); ++i )
	{
		Json m = Json::Obj();
		m.Set( "index", (int)i );
		m.Set( "name", d.modes[ i ].name );
		m.Set( "channels", d.modes[ i ].Footprint() );
		a.Push( m );
	}
	return a;
}

Json LibrarySearch( ApiCtx& c, const Json& args )
{
	const std::string q = ToLower( ArgStr( args, "query", true ) );
	const std::string k = ToLower( ArgStr( args, "kind", false ) );
	const int limit     = Clamp( ArgInt( args, "limit", false, 20 ), 1, 50 );
	//every word of the query must appear in manufacturer, name or id
	std::vector< std::string > words;
	for( size_t p = 0; p < q.size(); )
	{
		size_t e = q.find( ' ', p );
		if( e == std::string::npos ) e = q.size();
		if( e > p ) words.push_back( q.substr( p, e - p ) );
		p = e + 1;
	}
	if( words.empty() ) Fail( "bad_args", "argument 'query' is empty" );
	Json a    = Json::Arr();
	int total = 0;
	for( auto& up : c.app.lib.defs )
	{
		const FixtureDef& d = *up;
		if( !k.empty() && ToLower( KindName( d.kind ) ) != k ) continue;
		const std::string hay = ToLower( d.manufacturer + " " + d.name + " " + d.shortName + " " + d.id );
		bool all = true;
		for( auto& w : words )
			if( hay.find( w ) == std::string::npos ) { all = false; break; }
		if( !all ) continue;
		if( ++total > limit ) continue;
		Json j = Json::Obj();
		j.Set( "defId", d.id );
		j.Set( "manufacturer", d.manufacturer );
		j.Set( "name", d.name );
		j.Set( "kind", KindName( d.kind ) );
		j.Set( "modes", ModeList( d ) );
		a.Push( j );
	}
	Json r = Json::Obj();
	r.Set( "total", total );
	r.Set( "results", a );
	return r;
}

Json LibraryGet( ApiCtx& c, const Json& args )
{
	const std::string id = ArgStr( args, "defId", true );
	const FixtureDef* d  = c.app.lib.Find( id );
	if( !d ) Fail( "not_found", "no fixture type '" + id + "' (use library.search)" );
	Json r = Json::Obj();
	r.Set( "defId", d->id );
	r.Set( "manufacturer", d->manufacturer );
	r.Set( "name", d->name );
	r.Set( "kind", KindName( d->kind ) );
	r.Set( "heads", d->Heads() );
	r.Set( "size", Vec( d->dims ) );
	r.Set( "beam", d->beamMin == d->beamMax ? Json( R3( d->beamMin ) ) : Json( std::to_string( (int)d->beamMin ) + "-" + std::to_string( (int)d->beamMax ) ) );
	Json modes = Json::Arr();
	for( size_t i = 0; i < d->modes.size(); ++i )
	{
		const Mode& mo = d->modes[ i ];
		Json m         = Json::Obj();
		m.Set( "index", (int)i );
		m.Set( "name", mo.name );
		m.Set( "channels", mo.Footprint() );
		Json ch = Json::Arr();
		for( auto& cc : mo.ch )
		{
			std::string t = cc.name.empty() ? cc.key : cc.name;
			if( cc.isFine ) t += " (fine)";
			ch.Push( t );
		}
		m.Set( "channelList", ch );
		modes.Push( m );
	}
	r.Set( "modes", modes );
	return r;
}

//---------------------------------------------------------------- patch
//Coordinates (also in the command descriptions): metres, origin = centre of the stage at hall floor level,
//x = to the right seen from the audience (+X = stage right), y = up, z = towards the audience (+Z = front).
const char* kCoords = "Coordinates in metres: origin = stage centre at hall floor level, +x = right (seen from the audience), +y = up, +z = towards the audience. Rotation [x, y, z] in degrees.";

bool IsMover( const FixtureDef* d ) { return d && ( d->kind == Kind::MovingHead || d->kind == Kind::Scanner ); }
//default rotation like the "Add fixture" dialog: hanging lamps point down, floor lamps up / slightly back
V3 DefaultRot( const FixtureDef* d, float y )
{
	const bool mh = IsMover( d );
	if( y > 2.5f ) return V3( mh ? 180.0f : 150.0f, 0, 0 );
	return V3( mh ? 0.0f : -20.0f, 0, 0 );
}
int ModeArg( const FixtureDef& d, const Json& args )
{
	const Json* m = Arg( args, "mode", false );
	if( !m ) return 0;
	if( m->IsNum() )
	{
		const int i = m->I();
		if( i < 0 || i >= (int)d.modes.size() ) Fail( "bad_args", "mode index " + std::to_string( i ) + " does not exist (0.." + std::to_string( d.modes.size() - 1 ) + ")" );
		return i;
	}
	if( m->IsStr() )
	{
		const int i = d.FindMode( m->s );
		if( i < 0 ) Fail( "bad_args", "mode '" + m->s + "' does not exist (library.get lists the modes)" );
		return i;
	}
	Fail( "bad_args", "argument 'mode' must be a mode index or name" );
}
//"free" / "truss 2" / "stand 0" (as show.get writes it)
void ParseMount( const Show& s, const std::string& t, MountType& type, int& idx )
{
	const std::string l = ToLower( t );
	idx                 = -1;
	if( l == "free" ) { type = MountType::Free; return; }
	int n = -1;
	if( sscanf( l.c_str(), "truss %d", &n ) == 1 )
	{
		if( n < 0 || n >= (int)s.trusses.size() ) Fail( "not_found", "no truss " + std::to_string( n ) );
		type = MountType::Truss;
		idx  = n;
		return;
	}
	if( sscanf( l.c_str(), "stand %d", &n ) == 1 )
	{
		if( n < 0 || n >= (int)s.stands.size() ) Fail( "not_found", "no stand " + std::to_string( n ) );
		type = MountType::Stand;
		idx  = n;
		return;
	}
	Fail( "bad_args", "mount must be \"free\", \"truss <index>\" or \"stand <index>\"" );
}
Json FixtureBrief( const FixtureInst& f )
{
	Json j = Json::Obj();
	j.Set( "id", f.id );
	j.Set( "name", f.name );
	j.Set( "universe", f.universe );
	j.Set( "address", f.address );
	j.Set( "channels", f.Footprint() );
	j.Set( "pos", Vec( f.pos ) );
	j.Set( "mount", MountText( f ) );
	return j;
}
//channel keys universe * 1000 + channel (Show::RemapChannels, Bridge::RemapChannels)
void RemapMoved( App& app, const std::map< int, std::pair< int, int > >& oldUA, const std::map< int, int >& oldFp )
{
	std::map< int64_t, int64_t > m;
	for( auto& f : app.show.fixtures )
	{
		auto it = oldUA.find( f.id );
		if( it == oldUA.end() || ( it->second.first == f.universe && it->second.second == f.address ) ) continue;
		const int n = std::min( f.Footprint(), oldFp.at( f.id ) );
		for( int k = 0; k < n; ++k ) m[ (int64_t)it->second.first * 1000 + it->second.second + k ] = (int64_t)f.universe * 1000 + f.address + k;
	}
	if( m.empty() ) return;
	app.show.RemapChannels( m );
	app.bridge.RemapChannels( m );
}
void EnsureUniverse( Show& s, int uni )
{
	while( s.UniIndex( uni ) < 0 ) s.AddUniverse();
}

Json PatchAdd( ApiCtx& c, const Json& args )
{
	App& app            = c.app;
	Show& s             = app.show;
	const std::string id = ArgStr( args, "defId", true );
	const FixtureDef* d  = app.lib.Find( id );
	if( !d ) Fail( "not_found", "no fixture type '" + id + "' (use library.search)" );
	if( d->modes.empty() ) Fail( "bad_args", "fixture type has no modes" );
	const int mode = ModeArg( *d, args );
	const int fp   = d->modes[ mode ].Footprint();
	//placement first: "points" may give the count
	const Json* pl         = Arg( args, "placement", false );
	const std::string type = pl ? ( pl->IsObj() ? ( *pl )[ "type" ].Str() : std::string( "?" ) ) : std::string( "front" );
	int count              = ArgInt( args, "count", false, type == "points" && pl ? (int)( *pl )[ "points" ].Size() : 1 );
	if( count < 1 || count > 200 ) Fail( "bad_args", "count must be 1..200" );
	int uni = ArgInt( args, "universe", false, 1 );
	if( uni < 1 || uni > 64 ) Fail( "bad_args", "universe must be 1..64" );
	int addr = ArgInt( args, "address", false, 0 );
	if( addr && ( addr < 1 || addr + fp - 1 > 512 ) ) Fail( "bad_args", "address must be 1.." + std::to_string( 513 - fp ) + " for " + std::to_string( fp ) + " channels" );
	if( addr && s.UniIndex( uni ) >= 0 && s.Overlaps( uni, addr, fp, -1 ) )
		Fail( "address_conflict", "address " + std::to_string( uni ) + "." + std::to_string( addr ) + " is taken; next free: " + std::to_string( s.FreeAddress( uni, fp ) ) );
	const std::string nameT = ArgStr( args, "name", false );
	V3 rotAll;
	const bool rotGiven = ArgVec( args, "rot", false, rotAll, 360 );
	//positions
	std::vector< V3 > pos( count );
	int truss = -1, stand = -2;//stand -1 = a new stand per lamp
	const float floorY = s.stage.deck ? s.stage.deckHeight : 0.0f;
	if( type == "front" || type == "back" )
	{
		const float spacing = (float)ArgNum( pl ? *pl : Json::Obj(), "spacing", false, 1.2, 0.1, 20 );
		const float z       = type == "front" ? s.stage.depth * 0.5f - 0.4f : -s.stage.depth * 0.5f + 0.4f;
		for( int i = 0; i < count; ++i ) pos[ i ] = V3( ( i - ( count - 1 ) * 0.5f ) * spacing, floorY, z );
	}
	else if( type == "line" )
	{
		V3 a, b;
		ArgVec( *pl, "from", true, a );
		ArgVec( *pl, "to", true, b );
		for( int i = 0; i < count; ++i ) pos[ i ] = count == 1 ? ( a + b ) * 0.5f : a + ( b - a ) * ( (float)i / ( count - 1 ) );
	}
	else if( type == "arc" )
	{
		V3 ctr;
		ArgVec( *pl, "center", true, ctr );
		const float r  = (float)ArgNum( *pl, "radius", true, 0, 0.1, 100 );
		const float a0 = (float)ArgNum( *pl, "fromDeg", false, -60, -360, 360 ), a1 = (float)ArgNum( *pl, "toDeg", false, 60, -360, 360 );
		for( int i = 0; i < count; ++i )
		{
			const float t   = count == 1 ? 0.5f : (float)i / ( count - 1 );
			const float ang = ( a0 + ( a1 - a0 ) * t ) * 0.0174532925f;//0 = towards the audience (+z), 90 = +x
			pos[ i ]        = ctr + V3( sinf( ang ) * r, 0, cosf( ang ) * r );
		}
	}
	else if( type == "points" )
	{
		const Json& p = ( *pl )[ "points" ];
		if( !p.IsArr() || (int)p.a.size() != count ) Fail( "bad_args", "placement.points must be an array with one [x, y, z] per fixture" );
		for( int i = 0; i < count; ++i ) pos[ i ] = ToVec( p.a[ i ], "placement.points[" + std::to_string( i ) + "]" );
	}
	else if( type == "truss" )
	{
		truss = ArgInt( *pl, "truss", true );
		if( truss < 0 || truss >= (int)s.trusses.size() ) Fail( "not_found", "no truss " + std::to_string( truss ) + " (truss.add creates one)" );
		const Truss& t = s.trusses[ truss ];
		for( int i = 0; i < count; ++i )
		{
			const float u = ( i + 0.5f ) / count;
			pos[ i ]      = t.a + ( t.b - t.a ) * u - V3( 0, t.size * 0.5f + 0.02f + ( IsMover( d ) ? 0.0f : 0.05f ), 0 );
		}
	}
	else if( type == "stand" )
	{
		stand = ArgInt( *pl, "stand", false, -1 );
		if( stand >= (int)s.stands.size() || stand < -1 ) Fail( "not_found", "no stand " + std::to_string( stand ) + " (omit it for a new stand per fixture)" );
	}
	else
		Fail( "bad_args", "placement.type must be front, back, line, arc, points, truss or stand" );
	//addresses: given -> from there on, else the first free ones (like the dialog); a full universe goes on in the next
	const int uniCount0 = (int)s.universes.size();
	EnsureUniverse( s, uni );
	std::vector< int > ids;
	int next = addr;
	for( int i = 0; i < count; ++i )
	{
		int a = s.FreeAddress( uni, fp, addr ? next : 1 );
		if( !a )
		{
			if( ++uni > 64 )
			{
				s.fixtures.erase( std::remove_if( s.fixtures.begin(), s.fixtures.end(), [ & ]( const FixtureInst& f ) { return std::find( ids.begin(), ids.end(), f.id ) != ids.end(); } ), s.fixtures.end() );
				Fail( "no_room", "no free DMX addresses left" );
			}
			EnsureUniverse( s, uni );
			a = s.FreeAddress( uni, fp );
		}
		std::string nm;
		if( !nameT.empty() )
		{
			nm         = nameT;
			size_t h   = nm.find( '#' );
			if( h != std::string::npos ) nm.replace( h, 1, std::to_string( i + 1 ) );
			else if( count > 1 ) nm += " " + std::to_string( i + 1 );
		}
		FixtureInst* f = app.AddFixture( d, mode, uni, a, pos[ i ], rotGiven ? rotAll : DefaultRot( d, pos[ i ].y ), nm );
		if( !f ) Fail( "internal", "fixture could not be added" );
		ids.push_back( f->id );
		next = a + fp;
	}
	//mounts (pointers are found again: the fixture list grew)
	if( truss >= 0 )
		for( int id : ids ) s.Attach( *s.FindFixture( id ), MountType::Truss, truss );
	if( stand >= -1 && type == "stand" )
	{
		std::vector< FixtureInst* > fx;
		for( int id : ids ) fx.push_back( s.FindFixture( id ) );
		if( stand < 0 )
			for( auto* f : fx ) s.PlaceOnStand( { f }, s.AddStand() );
		else
			s.PlaceOnStand( fx, stand );
		if( rotGiven )
			for( auto* f : fx ) f->rot = rotAll;
	}
	app.sel = ids;
	Json r  = Json::Obj();
	Json fl = Json::Arr();
	for( int id : ids ) fl.Push( FixtureBrief( *s.FindFixture( id ) ) );
	r.Set( "ids", IdList( ids ) );
	r.Set( "fixtures", fl );
	r.Set( "universesAdded", (int)s.universes.size() - uniCount0 );
	c.label = Fmt( L( "%d× %s hinzugefügt" ), count, d->name.c_str() );
	return r;
}

Json PatchUpdate( ApiCtx& c, const Json& args )
{
	App& app                   = c.app;
	Show& s                    = app.show;
	const std::vector< int > ids = ArgIds( s, args );
	const bool many            = ids.size() > 1;
	if( many && ( Arg( args, "address", false ) || Arg( args, "pos", false ) ) ) Fail( "bad_args", "'address' and 'pos' only for one fixture (patch.readdress / 'offset' for several)" );
	//old state: undone completely when a check fails
	const std::vector< FixtureInst > old  = s.fixtures;
	const std::vector< Stand > oldStands  = s.stands;
	std::map< int, std::pair< int, int > > oldUA;
	std::map< int, int > oldFp;
	for( auto& f : s.fixtures ) { oldUA[ f.id ] = { f.universe, f.address }; oldFp[ f.id ] = f.Footprint(); }
	auto rollback = [ & ]( const std::string& code, const std::string& msg ) {
		s.fixtures = old;
		s.stands   = oldStands;
		Fail( code, msg );
	};
	const std::string nameT = ArgStr( args, "name", false );
	const int uni           = ArgInt( args, "universe", false, 0 );
	if( Arg( args, "universe", false ) && ( uni < 1 || uni > 64 ) ) Fail( "bad_args", "universe must be 1..64" );
	const int addr = ArgInt( args, "address", false, 0 );
	if( Arg( args, "address", false ) && ( addr < 1 || addr > 512 ) ) Fail( "bad_args", "address must be 1..512" );
	V3 pos, rot, off;
	const bool hasPos = ArgVec( args, "pos", false, pos ), hasRot = ArgVec( args, "rot", false, rot, 360 ), hasOff = ArgVec( args, "offset", false, off, 50 );
	const std::string mount = ArgStr( args, "mount", false );
	int n = 0;
	for( int id : ids )
	{
		FixtureInst& f = *s.FindFixture( id );
		if( !nameT.empty() )
		{
			f.name   = nameT;
			size_t h = f.name.find( '#' );
			if( h != std::string::npos ) f.name.replace( h, 1, std::to_string( n + 1 ) );
			else if( many ) f.name += " " + std::to_string( n + 1 );
		}
		if( Arg( args, "mode", false ) )
		{
			if( !f.def ) rollback( "bad_args", "fixture " + std::to_string( id ) + " has no fixture type loaded" );
			const int m = ModeArg( *f.def, args );
			if( m != f.mode ) { f.mode = m; s.Home( f ); }
		}
		if( uni ) f.universe = uni;
		if( addr ) f.address = addr;
		if( hasPos ) f.pos = pos;
		if( hasOff ) f.pos += off;
		if( hasRot ) f.rot = rot;
		if( Arg( args, "invertPan", false ) ) f.invertPan = ArgBool( args, "invertPan", false );
		if( Arg( args, "invertTilt", false ) ) f.invertTilt = ArgBool( args, "invertTilt", false );
		++n;
	}
	if( !mount.empty() )
	{
		MountType mt;
		int mi;
		ParseMount( s, mount, mt, mi );
		if( mt == MountType::Stand )
		{
			std::vector< FixtureInst* > fx;
			for( int id : ids ) fx.push_back( s.FindFixture( id ) );
			s.PlaceOnStand( fx, mi );
		}
		else
			for( int id : ids )
			{
				FixtureInst& f = *s.FindFixture( id );
				if( mt == MountType::Truss ) s.HangOnTruss( f, mi );
				else s.Attach( f, MountType::Free, -1 );
			}
	}
	//addresses: no new overlap, inside the universe
	for( int id : ids )
	{
		FixtureInst& f = *s.FindFixture( id );
		const int fp   = f.Footprint();
		if( f.address + fp - 1 > 512 ) rollback( "address_conflict", f.name + ": " + std::to_string( fp ) + " channels from address " + std::to_string( f.address ) + " do not fit into the universe" );
		const bool before = [ & ] {
			for( auto& o : old )
				if( o.id != id && o.universe == oldUA[ id ].first && oldUA[ id ].second <= o.address + o.Footprint() - 1 && o.address <= oldUA[ id ].second + oldFp[ id ] - 1 ) return true;
			return false;
		}();
		if( !before && s.Overlaps( f.universe, f.address, fp, f.id ) )
		{
			const int fu = f.universe, ff = s.FreeAddress( f.universe, fp, 1, f.id );
			rollback( "address_conflict", f.name + ": address " + std::to_string( fu ) + "." + std::to_string( f.address ) + " overlaps another fixture; next free: " + std::to_string( ff ) );
		}
	}
	for( int id : ids ) EnsureUniverse( s, s.FindFixture( id )->universe );
	RemapMoved( app, oldUA, oldFp );
	s.dirty = true;
	++s.dmxVersion;
	Json r  = Json::Obj();
	Json fl = Json::Arr();
	for( int id : ids ) fl.Push( FixtureBrief( *s.FindFixture( id ) ) );
	r.Set( "fixtures", fl );
	c.label = Fmt( L( "%d Lampe(n) geändert" ), (int)ids.size() );
	return r;
}

Json PatchRemove( ApiCtx& c, const Json& args )
{
	App& app                     = c.app;
	const std::vector< int > ids = ArgIds( app.show, args );
	std::vector< int > keep;
	for( int id : app.sel )
		if( std::find( ids.begin(), ids.end(), id ) == ids.end() ) keep.push_back( id );
	const size_t stands0 = app.show.stands.size();
	app.sel              = ids;
	app.DeleteSelected();
	app.sel = keep;
	Json r  = Json::Obj();
	r.Set( "removed", (int)ids.size() );
	r.Set( "standsRemoved", (int)( stands0 - app.show.stands.size() ) );
	c.label = Fmt( L( "%d Lampe(n) gelöscht" ), (int)ids.size() );
	return r;
}

Json PatchReaddress( ApiCtx& c, const Json& args )
{
	App& app                     = c.app;
	Show& s                      = app.show;
	const std::vector< int > ids = ArgIds( s, args );
	const int uni                = ArgInt( args, "universe", false, s.FindFixture( ids[ 0 ] )->universe );
	const int start              = ArgInt( args, "start", false, 1 );
	if( uni < 1 || uni > 64 ) Fail( "bad_args", "universe must be 1..64" );
	if( start < 1 || start > 512 ) Fail( "bad_args", "start must be 1..512" );
	const std::vector< FixtureInst > old = s.fixtures;
	std::map< int, std::pair< int, int > > oldUA;
	std::map< int, int > oldFp;
	for( auto& f : s.fixtures ) { oldUA[ f.id ] = { f.universe, f.address }; oldFp[ f.id ] = f.Footprint(); }
	//take them out of the patch first, then one after the other from "start" (other fixtures are skipped)
	for( int id : ids ) s.FindFixture( id )->universe = -1;
	EnsureUniverse( s, uni );
	int cur = start;
	for( int id : ids )
	{
		FixtureInst& f = *s.FindFixture( id );
		const int a    = s.FreeAddress( uni, f.Footprint(), cur );
		if( !a )
		{
			s.fixtures = old;
			Fail( "no_room", "universe " + std::to_string( uni ) + " has no room for all fixtures from address " + std::to_string( start ) );
		}
		f.universe = uni;
		f.address  = a;
		cur        = a + f.Footprint();
	}
	RemapMoved( app, oldUA, oldFp );
	s.dirty = true;
	++s.dmxVersion;
	Json r  = Json::Obj();
	Json fl = Json::Arr();
	for( int id : ids ) fl.Push( FixtureBrief( *s.FindFixture( id ) ) );
	r.Set( "fixtures", fl );
	c.label = Fmt( L( "%d Lampe(n) neu adressiert" ), (int)ids.size() );
	return r;
}

Json UniverseAdd( ApiCtx& c, const Json& args )
{
	Show& s           = c.app.show;
	const std::string nm = ArgStr( args, "name", false );
	if( s.universes.size() >= 64 ) Fail( "no_room", "at most 64 universes" );
	const int n = s.AddUniverse();
	if( !nm.empty() ) s.universes[ s.UniIndex( n ) ].name = nm;
	s.dirty = true;
	Json r  = Json::Obj();
	r.Set( "num", n );
	c.label = Fmt( L( "Universe %d hinzugefügt" ), n );
	return r;
}

//---------------------------------------------------------------- stage: trusses, stands, stage settings
int ArgIndex( const Json& args, const char* k, size_t n, const char* what )
{
	const int i = ArgInt( args, k, true );
	if( i < 0 || i >= (int)n ) Fail( "not_found", std::string( "no " ) + what + " " + std::to_string( i ) );
	return i;
}
Json TrussJson( const Show& s, int i )
{
	Json j = Json::Obj();
	j.Set( "index", i );
	j.Set( "a", Vec( s.trusses[ i ].a ) );
	j.Set( "b", Vec( s.trusses[ i ].b ) );
	j.Set( "size", R3( s.trusses[ i ].size ) );
	return j;
}
Json StandJson( const Show& s, int i )
{
	Json j = Json::Obj();
	j.Set( "index", i );
	j.Set( "pos", Vec( s.stands[ i ].pos ) );
	j.Set( "height", R3( s.stands[ i ].height ) );
	j.Set( "yaw", R3( s.stands[ i ].yaw ) );
	j.Set( "bar", R3( s.stands[ i ].bar ) );
	return j;
}
void TrussArgs( Truss& t, const Json& args )
{
	ArgVec( args, "a", false, t.a );
	ArgVec( args, "b", false, t.b );
	t.size = (float)ArgNum( args, "size", false, t.size, 0.1, 1.0 );
	if( Len( t.b - t.a ) < 0.1f ) Fail( "bad_args", "truss ends 'a' and 'b' must be at least 0.1 m apart" );
}
Json TrussAdd( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.trusses.size() >= 100 ) Fail( "no_room", "at most 100 trusses" );
	Truss t;
	ArgVec( args, "a", true, t.a );
	ArgVec( args, "b", true, t.b );
	TrussArgs( t, args );
	s.trusses.push_back( t );
	s.dirty = true;
	c.label = L( "Traverse hinzugefügt" );
	return TrussJson( s, (int)s.trusses.size() - 1 );
}
Json TrussUpdate( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.trusses.size(), "truss" );
	Truss t     = s.trusses[ i ];
	TrussArgs( t, args );
	s.trusses[ i ] = t;//mounted fixtures follow (UpdateMounts)
	s.dirty        = true;
	c.label        = Fmt( L( "Traverse %d geändert" ), i );
	return TrussJson( s, i );
}
Json TrussRemove( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.trusses.size(), "truss" );
	const int n = s.MountedCount( MountType::Truss, i );
	s.RemoveTruss( i );
	Json r = Json::Obj();
	r.Set( "fixturesFreed", n );
	c.label = Fmt( L( "Traverse %d gelöscht" ), i );
	return r;
}
void StandArgs( Stand& t, const Json& args )
{
	ArgVec( args, "pos", false, t.pos );
	t.height = (float)ArgNum( args, "height", false, t.height, 0.3, 12 );
	t.yaw    = (float)ArgNum( args, "yaw", false, t.yaw, -360, 360 );
	t.bar    = (float)ArgNum( args, "bar", false, t.bar, 0, 6 );
}
Json StandAdd( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.stands.size() >= 200 ) Fail( "no_room", "at most 200 stands" );
	int i = s.AddStand();//free spot beside the stage, turned to the centre
	if( Arg( args, "pos", false ) && !Arg( args, "yaw", false ) )
	{
		V3 p;
		ArgVec( args, "pos", true, p );
		s.stands[ i ].yaw = atan2f( p.x, p.z ) * 57.2957795f;//front towards the stage centre
	}
	try
	{
		StandArgs( s.stands[ i ], args );
	}
	catch( ... )
	{
		s.stands.pop_back();
		throw;
	}
	c.label = L( "Stativ hinzugefügt" );
	return StandJson( s, i );
}
Json StandUpdate( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.stands.size(), "stand" );
	Stand t     = s.stands[ i ];
	StandArgs( t, args );
	s.stands[ i ] = t;
	s.dirty       = true;
	c.label       = Fmt( L( "Stativ %d geändert" ), i );
	return StandJson( s, i );
}
Json StandRemove( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.stands.size(), "stand" );
	const int n = s.MountedCount( MountType::Stand, i );
	s.RemoveStand( i );
	Json r = Json::Obj();
	r.Set( "fixturesFreed", n );
	c.label = Fmt( L( "Stativ %d gelöscht" ), i );
	return r;
}
Json StageJson( const Show& s )
{
	const StageCfg& g = s.stage;
	Json r            = Json::Obj();
	r.Set( "width", R3( g.width ) );
	r.Set( "depth", R3( g.depth ) );
	r.Set( "deck", g.deck );
	r.Set( "deckHeight", R3( g.deckHeight ) );
	r.Set( "backWall", g.backWall );
	r.Set( "wallHeight", R3( g.wallHeight ) );
	r.Set( "haze", R3( g.haze ) );
	r.Set( "environment", g.environment == 1 ? "outdoor" : "hall" );
	r.Set( "stageFloorY", R3( g.deck ? g.deckHeight : 0.0f ) );
	r.Set( "coordinates", kCoords );
	return r;
}
Json StageGet( ApiCtx& c, const Json& ) { return StageJson( c.app.show ); }
Json StageSet( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	StageCfg& g = s.stage;
	StageCfg n  = g;
	n.width      = (float)ArgNum( args, "width", false, n.width, 2, 80 );
	n.depth      = (float)ArgNum( args, "depth", false, n.depth, 2, 60 );
	n.deck       = ArgBool( args, "deck", n.deck );
	n.deckHeight = (float)ArgNum( args, "deckHeight", false, n.deckHeight, 0, 4 );
	n.backWall   = ArgBool( args, "backWall", n.backWall );
	n.wallHeight = (float)ArgNum( args, "wallHeight", false, n.wallHeight, 2, 40 );
	n.haze       = (float)ArgNum( args, "haze", false, n.haze, 0, 1 );
	const std::string env = ArgStr( args, "environment", false );
	if( !env.empty() )
	{
		if( env != "hall" && env != "outdoor" ) Fail( "bad_args", "environment must be \"hall\" or \"outdoor\"" );
		n.environment = env == "outdoor" ? 1 : 0;
	}
	g       = n;
	s.dirty = true;
	c.label = L( "Bühne geändert" );
	return StageJson( s );
}
Json MountAuto( ApiCtx& c, const Json& args )
{
	Show& s           = c.app.show;
	const float dist  = (float)ArgNum( args, "maxDist", false, 0.7, 0.05, 5 );
	int before        = 0, after = 0;
	for( auto& f : s.fixtures ) before += f.mount == MountType::Truss;
	s.AutoMount( dist );
	for( auto& f : s.fixtures ) after += f.mount == MountType::Truss;
	Json r = Json::Obj();
	r.Set( "attached", after - before );
	c.label = Fmt( L( "%d Lampe(n) an Traversen gehängt" ), after - before );
	return r;
}

//---------------------------------------------------------------- programmer (live values, no undo step)
bool OutputOn( const App& app ) { return app.show.output.artnet || app.show.output.sacn || app.show.output.enttec; }

//"ids" / "id" or "group": <index> -> fixture ids
std::vector< int > ArgTargets( Show& s, const Json& args )
{
	if( const Json* g = Arg( args, "group", false ) )
	{
		if( !g->IsNum() ) Fail( "bad_args", "argument 'group' must be a group index" );
		const int i = g->I();
		if( i < 0 || i >= (int)s.groups.size() ) Fail( "not_found", "no group " + std::to_string( i ) );
		std::vector< int > ids;
		for( int id : s.groups[ i ].fixtures )
			if( s.FindFixture( id ) ) ids.push_back( id );
		return ids;
	}
	if( !Arg( args, "id", false ) && !Arg( args, "ids", false ) )
	{
		std::vector< int > all;
		for( auto& f : s.fixtures ) all.push_back( f.id );
		return all;
	}
	return ArgIds( s, args );
}
//[r, g, b] 0..1 or "#rrggbb"
V3 ArgColor( const Json& j, const std::string& what )
{
	if( j.IsStr() )
	{
		unsigned v = 0;
		if( j.s.size() != 7 || j.s[ 0 ] != '#' || sscanf( j.s.c_str() + 1, "%6x", &v ) != 1 ) Fail( "bad_args", what + " must be \"#rrggbb\" or [r, g, b] 0..1" );
		return V3( ( ( v >> 16 ) & 255 ) / 255.0f, ( ( v >> 8 ) & 255 ) / 255.0f, ( v & 255 ) / 255.0f );
	}
	const V3 c = ToVec( j, what, 1 );
	if( c.x < 0 || c.y < 0 || c.z < 0 ) Fail( "bad_args", what + " values must be 0..1" );
	return c;
}
Attr AttrArg( const std::string& name )
{
	std::string k;
	for( char ch : ToLower( name ) )
		if( ( ch >= 'a' && ch <= 'z' ) || ( ch >= '0' && ch <= '9' ) ) k += ch;
	for( int i = 1; i < (int)Attr::Count; ++i )
	{
		std::string n;
		for( char ch : ToLower( AttrName( (Attr)i ) ) )
			if( ( ch >= 'a' && ch <= 'z' ) || ( ch >= '0' && ch <= '9' ) ) n += ch;
		if( n == k ) return (Attr)i;
	}
	Fail( "no_such_attr", "unknown attribute '" + name + "' (fixture.get lists them)" );
}

Json ProgrammerSet( ApiCtx& c, const Json& args )
{
	Show& s                      = c.app.show;
	const std::vector< int > ids = ArgTargets( s, args );
	const Json* dim              = Arg( args, "dimmer", false );
	const Json* col              = Arg( args, "color", false );
	const Json* attrs            = Arg( args, "attrs", false );
	const double kelvin          = ArgNum( args, "kelvin", false, 0, 1000, 20000 );
	const bool hasPan = Arg( args, "pan_deg", false ), hasTilt = Arg( args, "tilt_deg", false );
	const double pan  = ArgNum( args, "pan_deg", false, 0, -720, 720 ), tilt = ArgNum( args, "tilt_deg", false, 0, -360, 360 );
	const double dv   = ArgNum( args, "dimmer", false, 0, 0, 1 );
	V3 rgb;
	if( col ) rgb = ArgColor( *col, "argument 'color'" );
	if( attrs && !attrs->IsObj() ) Fail( "bad_args", "argument 'attrs' must be an object like {\"zoom\": 0.5}" );
	std::vector< std::pair< Attr, float > > extra;
	if( attrs )
		for( auto& kv : attrs->o )
		{
			if( !kv.second.IsNum() || kv.second.n < 0 || kv.second.n > 1 ) Fail( "bad_args", "attrs." + kv.first + " must be 0..1" );
			extra.push_back( { AttrArg( kv.first ), (float)kv.second.n } );
		}
	if( !dim && !col && !kelvin && !hasPan && !hasTilt && extra.empty() ) Fail( "bad_args", "nothing to set (dimmer, color, kelvin, pan_deg, tilt_deg, attrs)" );
	int changed = 0;
	Json skipped = Json::Arr();
	auto skip    = [ & ]( int id, const char* what ) {
		Json j = Json::Obj();
		j.Set( "id", id );
		j.Set( "attr", what );
		skipped.Push( j );
	};
	for( int id : ids )
	{
		FixtureInst& f = *s.FindFixture( id );
		bool any       = false;
		if( dim ) { if( s.HasAttr( f, Attr::Dimmer ) ) { s.SetAttr( f, Attr::Dimmer, (float)dv ); any = true; } else skip( id, "dimmer" ); }
		if( col ) { if( s.HasColor( f ) ) { s.SetColor( f, rgb ); any = true; } else skip( id, "color" ); }
		if( kelvin ) { if( s.HasKelvin( f ) ) { s.SetKelvin( f, (float)kelvin ); any = true; } else skip( id, "kelvin" ); }
		if( hasPan ) { if( s.HasAttr( f, Attr::Pan ) ) { s.SetAttrDeg( f, Attr::Pan, (float)pan ); any = true; } else skip( id, "pan_deg" ); }
		if( hasTilt ) { if( s.HasAttr( f, Attr::Tilt ) ) { s.SetAttrDeg( f, Attr::Tilt, (float)tilt ); any = true; } else skip( id, "tilt_deg" ); }
		for( auto& e : extra )
		{
			if( s.HasAttr( f, e.first ) ) { s.SetAttr( f, e.first, e.second ); any = true; }
			else skip( id, AttrName( e.first ) );
		}
		changed += any;
	}
	Json r = Json::Obj();
	r.Set( "changed", changed );
	r.Set( "skipped", skipped );
	return r;
}
Json ProgrammerHome( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	const std::vector< int > ids = ArgTargets( s, args );
	for( int id : ids ) s.Home( *s.FindFixture( id ) );
	Json r = Json::Obj();
	r.Set( "changed", (int)ids.size() );
	return r;
}
Json FixtureAim( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	const std::vector< int > ids = ArgTargets( s, args );
	V3 t;
	ArgVec( args, "target", true, t );
	int n = 0;
	Json skipped = Json::Arr();
	for( int id : ids )
	{
		if( App::AimAt( s, *s.FindFixture( id ), t ) ) ++n;
		else skipped.Push( id );
	}
	Json r = Json::Obj();
	r.Set( "aimed", n );
	r.Set( "skipped", skipped );//no pan / tilt, or the point is out of reach
	return r;
}

//---------------------------------------------------------------- groups
void GroupArgs( Show& s, GroupFader& g, const Json& args )
{
	if( Arg( args, "name", false ) ) g.name = ArgStr( args, "name", true );
	if( Arg( args, "id", false ) || Arg( args, "ids", false ) ) g.fixtures = ArgIds( s, args );
	const std::string kind = ArgStr( args, "kind", false );
	if( !kind.empty() )
	{
		if( kind != "attribute" && kind != "color" ) Fail( "bad_args", "kind must be \"attribute\" or \"color\"" );
		g.kind = kind == "color" ? 1 : 0;
	}
	if( Arg( args, "attr", false ) ) g.attr = AttrArg( ArgStr( args, "attr", true ) );
	const std::string mode = ArgStr( args, "mode", false );
	if( !mode.empty() )
	{
		if( mode != "programmer" && mode != "submaster" ) Fail( "bad_args", "mode must be \"programmer\" or \"submaster\"" );
		g.mode = mode == "submaster" ? 1 : 0;
	}
	if( g.mode == 1 && !( g.kind == 0 && g.attr == Attr::Dimmer ) ) Fail( "bad_args", "a submaster must be kind attribute with attr dimmer" );
}
Json GroupJson( const Show& s, int i )
{
	const GroupFader& g = s.groups[ i ];
	Json j              = Json::Obj();
	j.Set( "index", i );
	j.Set( "name", g.name );
	j.Set( "fixtures", IdList( g.fixtures ) );
	j.Set( "kind", g.kind == 1 ? "color" : "attribute" );
	if( g.kind == 0 ) j.Set( "attr", AttrKey( g.attr ) );
	j.Set( "mode", g.Submaster() ? "submaster" : "programmer" );
	return j;
}
Json GroupAdd( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.groups.size() >= 200 ) Fail( "no_room", "at most 200 groups" );
	GroupFader g;
	g.name = ArgStr( args, "name", true );
	GroupArgs( s, g, args );
	if( g.fixtures.empty() ) Fail( "bad_args", "give the fixtures with 'ids'" );
	s.groups.push_back( g );
	s.dirty = true;
	c.label = Fmt( L( "Gruppe \"%s\" angelegt" ), g.name.c_str() );
	return GroupJson( s, (int)s.groups.size() - 1 );
}
Json GroupUpdate( ApiCtx& c, const Json& args )
{
	Show& s      = c.app.show;
	const int i  = ArgIndex( args, "index", s.groups.size(), "group" );
	GroupFader g = s.groups[ i ];
	GroupArgs( s, g, args );
	s.groups[ i ] = g;
	s.dirty       = true;
	c.label       = Fmt( L( "Gruppe \"%s\" geändert" ), g.name.c_str() );
	return GroupJson( s, i );
}
Json GroupRemove( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.groups.size(), "group" );
	c.label     = Fmt( L( "Gruppe \"%s\" gelöscht" ), s.groups[ i ].name.c_str() );
	s.groups.erase( s.groups.begin() + i );
	s.dirty = true;
	Json r  = Json::Obj();
	r.Set( "removed", i );
	return r;
}
Json GroupSet( ApiCtx& c, const Json& args )
{
	Show& s       = c.app.show;
	const int i   = ArgIndex( args, "index", s.groups.size(), "group" );
	GroupFader& g = s.groups[ i ];
	g.value       = (float)ArgNum( args, "value", false, g.value, 0, 1 );
	g.hue         = (float)ArgNum( args, "hue", false, g.hue, 0, 1 );
	g.sat         = (float)ArgNum( args, "sat", false, g.sat, 0, 1 );
	s.ApplyGroup( i );
	Json r = Json::Obj();
	r.Set( "index", i );
	r.Set( "value", R3( g.value ) );
	return r;
}

//---------------------------------------------------------------- palettes
Json PaletteJson( const Palette& p )
{
	Json j = Json::Obj();
	j.Set( "uid", p.uid );
	j.Set( "name", p.name );
	j.Set( "kind", p.kind == 1 ? "position" : "color" );
	if( p.kind == 0 ) j.Set( "color", Vec( p.color ) );
	else
	{
		Json ids = Json::Arr();
		for( auto& q : p.pos ) ids.Push( q.id );
		j.Set( "fixtures", ids );
	}
	return j;
}
Palette& ArgPalette( Show& s, const Json& args )
{
	const int uid = ArgInt( args, "uid", true );
	Palette* p    = s.FindPalette( (uint32_t)uid );
	if( !p ) Fail( "not_found", "no palette with uid " + std::to_string( uid ) );
	return *p;
}
Json PaletteAdd( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.palettes.size() >= 500 ) Fail( "no_room", "at most 500 palettes" );
	const std::string kind = ArgStr( args, "kind", false, "color" );
	Palette p;
	p.uid  = s.NewPaletteUid();
	p.name = ArgStr( args, "name", true );
	if( kind == "color" )
	{
		const Json* col = Arg( args, "color", true );
		p.color         = ArgColor( *col, "argument 'color'" );
	}
	else if( kind == "position" )
	{
		//the current pan / tilt of these fixtures (set them first with programmer.set or fixture.aim)
		const std::vector< int > ids = ArgIds( s, args );
		p.kind                       = 1;
		for( int id : ids )
			if( FixtureInst* f = s.FindFixture( id ) )
				if( s.HasAttr( *f, Attr::Pan ) || s.HasAttr( *f, Attr::Tilt ) )
				{
					p.pos.push_back( { id, s.GetAttrBase( *f, Attr::Pan ), s.GetAttrBase( *f, Attr::Tilt ) } );
					s.progPalPos[ id ] = p.uid;
				}
		if( p.pos.empty() ) Fail( "bad_args", "none of these fixtures has pan / tilt" );
	}
	else
		Fail( "bad_args", "kind must be \"color\" or \"position\"" );
	s.palettes.push_back( p );
	s.dirty = true;
	c.label = Fmt( L( "Palette \"%s\" angelegt" ), p.name.c_str() );
	return PaletteJson( s.palettes.back() );
}
Json PaletteUpdate( ApiCtx& c, const Json& args )
{
	Show& s          = c.app.show;
	Palette& p       = ArgPalette( s, args );
	const Palette before = p;
	if( Arg( args, "name", false ) ) p.name = ArgStr( args, "name", true );
	if( const Json* col = Arg( args, "color", false ) )
	{
		if( p.kind != 0 ) Fail( "bad_args", "'color' only for colour palettes" );
		p.color = ArgColor( *col, "argument 'color'" );
	}
	const uint32_t uid = p.uid;
	const int snaps    = s.UpdatePalette( uid, &before );//snapshots and the programmer follow
	s.dirty            = true;
	Json r             = PaletteJson( *s.FindPalette( uid ) );
	r.Set( "snapshotsChanged", snaps );
	c.label = Fmt( L( "Palette \"%s\" geändert" ), s.FindPalette( uid )->name.c_str() );
	return r;
}
Json PaletteApply( ApiCtx& c, const Json& args )
{
	Show& s                      = c.app.show;
	const Palette& p             = ArgPalette( s, args );
	const std::vector< int > ids = ArgTargets( s, args );
	const int n                  = s.ApplyPalette( p.uid, ids );
	Json r                       = Json::Obj();
	r.Set( "applied", n );
	return r;
}
Json PaletteRemove( ApiCtx& c, const Json& args )
{
	Show& s          = c.app.show;
	const Palette& p = ArgPalette( s, args );
	c.label          = Fmt( L( "Palette \"%s\" gelöscht" ), p.name.c_str() );
	s.DeletePalette( p.uid );
	Json r = Json::Obj();
	r.Set( "removed", true );
	return r;
}

//---------------------------------------------------------------- snapshots
int ArgSnap( Show& s, const Json& args )
{
	const int uid = ArgInt( args, "uid", true );
	const int i   = s.FindSnapUid( (uint32_t)uid );
	if( i < 0 ) Fail( "not_found", "no snapshot with uid " + std::to_string( uid ) );
	return i;
}
Json SnapJson( const Show& s, int i )
{
	const Snapshot& sn = s.snapshots[ i ];
	Json j             = Json::Obj();
	j.Set( "uid", sn.uid );
	j.Set( "name", sn.name );
	Json ids = Json::Arr();
	for( auto& f : sn.fix ) ids.Push( f.id );
	j.Set( "fixtures", ids );
	j.Set( "effects", (int)sn.effects.size() );
	j.Set( "fade", R3( sn.fade ) );
	j.Set( "master", R3( sn.master ) );
	j.Set( "active", sn.active );
	return j;
}
Json SnapshotRecord( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.snapshots.size() >= 999 ) Fail( "no_room", "at most 999 snapshots" );
	const std::string name = ArgStr( args, "name", true );
	std::vector< int > ids;
	if( Arg( args, "id", false ) || Arg( args, "ids", false ) ) ids = ArgIds( s, args );
	const bool fx   = ArgBool( args, "withEffects", true );
	const bool proj = ArgBool( args, "withProjectors", false ) && !s.projectors.empty();
	const float fade = (float)ArgNum( args, "fade", false, 1.0, 0, 600 );
	const float mst  = (float)ArgNum( args, "master", false, 1.0, 0, 1 );
	const int i      = s.TakeSnapshotOf( name, ids, fx, proj );
	s.snapshots[ i ].fade   = fade;
	s.snapshots[ i ].master = mst;
	c.label = Fmt( L( "Snapshot \"%s\" aufgenommen" ), name.c_str() );
	return SnapJson( s, i );
}
Json SnapshotUpdate( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgSnap( s, args );
	Snapshot& sn = s.snapshots[ i ];
	if( Arg( args, "name", false ) ) sn.name = ArgStr( args, "name", true );
	sn.fade   = (float)ArgNum( args, "fade", false, sn.fade, 0, 600 );
	sn.master = (float)ArgNum( args, "master", false, sn.master, 0, 1 );
	if( ArgBool( args, "recapture", false ) )
	{
		if( Arg( args, "id", false ) || Arg( args, "ids", false ) )
		{
			const std::vector< int > ids = ArgIds( s, args );
			s.RecaptureSnapshot( i, &ids );
		}
		else
			s.RecaptureSnapshot( i );
	}
	s.dirty = true;
	c.label = Fmt( L( "Snapshot \"%s\" geändert" ), s.snapshots[ i ].name.c_str() );
	return SnapJson( s, i );
}
Json SnapshotRemove( ApiCtx& c, const Json& args )
{
	Show& s           = c.app.show;
	const int i       = ArgSnap( s, args );
	const uint32_t uid = s.snapshots[ i ].uid;
	int cues           = 0;
	for( auto& q : s.cues ) cues += q.snap == uid;
	c.label = Fmt( L( "Snapshot \"%s\" gelöscht" ), s.snapshots[ i ].name.c_str() );
	s.RemoveSnapshot( i );
	Json r = Json::Obj();
	r.Set( "cuesWithoutSnapshot", cues );//these cues now only release (cue.update gives them another snapshot)
	return r;
}
Json SnapshotRecall( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgSnap( s, args );
	s.RecallSnapshot( i, ArgBool( args, "keepOthers", false ) );
	return SnapJson( s, i );
}
Json SnapshotRelease( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	Json r  = Json::Obj();
	if( !Arg( args, "uid", false ) )
	{
		r.Set( "released", s.ActiveSnapshots() );
		s.ReleaseAllSnapshots();
		return r;
	}
	const int i = ArgSnap( s, args );
	s.ReleaseSnapshot( i );
	r.Set( "released", 1 );
	return r;
}

//---------------------------------------------------------------- cue list
void CueArgs( Show& s, Cue& q, const Json& args )
{
	if( const Json* sn = Arg( args, "snapshot", false ) )
	{
		if( !sn->IsNum() || s.FindSnapUid( (uint32_t)sn->I() ) < 0 ) Fail( "not_found", "argument 'snapshot' must be the uid of a snapshot" );
		q.snap = (uint32_t)sn->I();
	}
	if( Arg( args, "name", false ) ) q.name = ArgStr( args, "name", true );
	if( Arg( args, "fade", false ) ) q.fade = (float)ArgNum( args, "fade", true, 0, -1, 600 );
	const std::string trig = ArgStr( args, "trigger", false );
	if( !trig.empty() )
	{
		if( trig == "go" ) q.trigger = 0;
		else if( trig == "follow" ) q.trigger = 1;
		else if( trig == "timecode" ) q.trigger = 2;
		else Fail( "bad_args", "trigger must be go, follow or timecode" );
	}
	q.wait    = (float)ArgNum( args, "wait", false, q.wait, 0, 3600 );
	q.tc      = ArgNum( args, "timecode", false, q.tc, 0, 86400 );
	q.release = ArgBool( args, "release", q.release );
}
Json CueJson( const Show& s, int i )
{
	static const char* kTrig[] = { "go", "follow", "timecode" };
	const Cue& q               = s.cues[ i ];
	Json j                     = Json::Obj();
	j.Set( "index", i );
	j.Set( "name", q.name );
	j.Set( "snapshot", q.snap );
	j.Set( "trigger", kTrig[ Clamp( q.trigger, 0, 2 ) ] );
	j.Set( "fade", R3( q.fade ) );
	j.Set( "wait", R3( q.wait ) );
	j.Set( "timecode", R3( q.tc ) );
	j.Set( "release", q.release );
	return j;
}
Json CueAdd( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.cues.size() >= 999 ) Fail( "no_room", "at most 999 cues" );
	Cue q;
	if( !Arg( args, "snapshot", false ) ) Fail( "bad_args", "missing argument 'snapshot' (uid from snapshot.record / show.get)" );
	CueArgs( s, q, args );
	if( q.name.empty() ) q.name = s.snapshots[ s.FindSnapUid( q.snap ) ].name;
	int at = ArgInt( args, "index", false, (int)s.cues.size() );
	if( at < 0 || at > (int)s.cues.size() ) Fail( "bad_args", "index must be 0.." + std::to_string( s.cues.size() ) );
	s.cues.insert( s.cues.begin() + at, q );
	if( s.cueCur >= at ) ++s.cueCur;//the running cue stays the same cue
	s.dirty = true;
	c.label = Fmt( L( "Cue \"%s\" angelegt" ), q.name.c_str() );
	return CueJson( s, at );
}
Json CueUpdate( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.cues.size(), "cue" );
	Cue q       = s.cues[ i ];
	CueArgs( s, q, args );
	s.cues[ i ] = q;
	s.dirty     = true;
	c.label     = Fmt( L( "Cue \"%s\" geändert" ), q.name.c_str() );
	return CueJson( s, i );
}
Json CueRemove( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.cues.size(), "cue" );
	c.label     = Fmt( L( "Cue \"%s\" gelöscht" ), s.cues[ i ].name.c_str() );
	s.cues.erase( s.cues.begin() + i );
	if( s.cueCur == i ) s.cueCur = -1;
	else if( s.cueCur > i ) --s.cueCur;
	s.dirty = true;
	Json r  = Json::Obj();
	r.Set( "removed", i );
	return r;
}
Json CueMove( ApiCtx& c, const Json& args )
{
	Show& s     = c.app.show;
	const int i = ArgIndex( args, "index", s.cues.size(), "cue" );
	const int to = ArgInt( args, "to", true );
	if( to < 0 || to >= (int)s.cues.size() ) Fail( "bad_args", "to must be 0.." + std::to_string( s.cues.size() - 1 ) );
	const Cue q = s.cues[ i ];
	s.cues.erase( s.cues.begin() + i );
	s.cues.insert( s.cues.begin() + to, q );
	if( s.cueCur == i ) s.cueCur = to;
	else if( i < s.cueCur && to >= s.cueCur ) --s.cueCur;
	else if( i > s.cueCur && to <= s.cueCur && s.cueCur >= 0 ) ++s.cueCur;
	s.dirty = true;
	c.label = Fmt( L( "Cue \"%s\" verschoben" ), q.name.c_str() );
	return CueJson( s, to );
}
Json CueState( const Show& s )
{
	Json r = Json::Obj();
	r.Set( "currentCue", s.cueCur );
	r.Set( "currentName", s.cueCur >= 0 && s.cueCur < (int)s.cues.size() ? s.cues[ s.cueCur ].name : std::string() );
	r.Set( "activeSnapshots", s.ActiveSnapshots() );
	return r;
}
Json CueGo( ApiCtx& c, const Json& args )
{
	Show& s = c.app.show;
	if( s.cues.empty() ) Fail( "not_found", "the cue list is empty" );
	int i = -1;
	if( Arg( args, "index", false ) ) i = ArgIndex( args, "index", s.cues.size(), "cue" );
	else if( s.cueCur + 1 >= (int)s.cues.size() ) Fail( "not_found", "already at the last cue" );
	s.CueGo( i );
	return CueState( s );
}
Json CueBack( ApiCtx& c, const Json& )
{
	c.app.show.CueBack();
	return CueState( c.app.show );
}
Json CueStop( ApiCtx& c, const Json& )
{
	c.app.show.CueStop();
	return CueState( c.app.show );
}

//---------------------------------------------------------------- master / blackout
Json MasterSet( ApiCtx& c, const Json& args )
{
	Show& s  = c.app.show;
	s.master = (float)ArgNum( args, "value", true, 1, 0, 10 );
	Json r   = Json::Obj();
	r.Set( "master", R3( s.master ) );
	return r;
}
Json Blackout( ApiCtx& c, const Json& args )
{
	c.app.SetBlackout( ArgBool( args, "on", true ) );
	Json r = Json::Obj();
	r.Set( "blackout", c.app.show.master <= 0.0001f );
	r.Set( "master", R3( c.app.show.master ) );
	return r;
}

//---------------------------------------------------------------- saving (PLAN_KI_API.md section 3: backup first, never another file)
std::string DirOf( const std::string& p )
{
	const size_t k = p.find_last_of( "\\/" );
	return k == std::string::npos ? std::string( "." ) : p.substr( 0, k );
}
bool FileThere( const std::string& p ) { return GetFileAttributesW( Widen( p ).c_str() ) != INVALID_FILE_ATTRIBUTES; }
std::string ShowFolder( App& app )
{
	if( !app.show.path.empty() ) return DirOf( app.show.path );
	const std::string d = app.exeDir + "\\Shows";
	CreateDirectoryW( Widen( d ).c_str(), nullptr );
	return d;
}
//the backups of one show, oldest first
std::vector< std::string > BackupsOf( const std::string& showPath )
{
	const std::string dir = DirOf( showPath ) + "\\_ki_backup", stem = FileStem( showPath ) + "_";
	std::vector< std::string > r;
	for( auto& f : ListFiles( dir, ".lightstage", false ) )
	{
		const std::string n = FileName( f );
		//<stem>_YYYYMMDD_HHMMSS.lightstage
		if( n.size() == stem.size() + 15 + 11 && n.compare( 0, stem.size(), stem ) == 0 ) r.push_back( f );
	}
	std::sort( r.begin(), r.end() );
	return r;
}
//copies the file that is about to be overwritten; keeps the newest 20
std::string BackupShowFile( const std::string& showPath )
{
	if( !FileThere( showPath ) ) return "";
	const std::string dir = DirOf( showPath ) + "\\_ki_backup";
	CreateDirectoryW( Widen( dir ).c_str(), nullptr );
	char t[ 32 ];
	const time_t now = time( nullptr );
	strftime( t, sizeof( t ), "%Y%m%d_%H%M%S", localtime( &now ) );
	const std::string dst = dir + "\\" + FileStem( showPath ) + "_" + t + ".lightstage";
	if( !CopyFileW( Widen( showPath ).c_str(), Widen( dst ).c_str(), FALSE ) ) Fail( "internal", "could not make the backup " + dst + " - not saved" );
	auto all = BackupsOf( showPath );
	for( size_t i = 0; i + 20 < all.size(); ++i ) DeleteFileW( Widen( all[ i ] ).c_str() );
	return dst;
}
void CheckSaveAllowed( App& app )
{
	if( !app.apiSave ) Fail( "save_disabled", "saving is switched off for AI clients in LightStage (tab Output / Interface: \"AI may save\")" );
}
Json SavedJson( App& app, const std::string& backup )
{
	Json r = Json::Obj();
	r.Set( "file", app.show.path );
	r.Set( "backup", backup );
	return r;
}
Json ShowSave( ApiCtx& c, const Json& )
{
	App& app = c.app;
	CheckSaveAllowed( app );
	if( app.show.path.empty() ) Fail( "needs_name", "the show has no file yet: use show.save_as with a name" );
	const std::string backup = BackupShowFile( app.show.path );
	if( !app.SaveShow( app.show.path ) ) Fail( "internal", "saving failed: " + app.status );
	return SavedJson( app, backup );
}
Json ShowSaveAs( ApiCtx& c, const Json& args )
{
	App& app         = c.app;
	CheckSaveAllowed( app );
	std::string name = ArgStr( args, "name", true );
	const std::string low = ToLower( name );
	if( low.size() > 11 && low.compare( low.size() - 11, 11, ".lightstage" ) == 0 ) name.resize( name.size() - 11 );
	if( name.empty() || name.size() > 80 || name.find_first_of( "\\/:*?\"<>|" ) != std::string::npos || name.find( ".." ) != std::string::npos || name[ 0 ] == '.' || name.back() == ' ' || name.back() == '.' )
		Fail( "bad_args", "'name' must be a plain file name (no folder, no \\ / : * ? \" < > |), 1..80 characters" );
	for( unsigned char ch : name )
		if( ch < 32 ) Fail( "bad_args", "'name' must not contain control characters" );
	const std::string target = ShowFolder( app ) + "\\" + name + ".lightstage";
	const bool same          = ToLower( target ) == ToLower( app.show.path );
	if( !same && FileThere( target ) )
	{
		std::string alt;
		for( int k = 2; k < 1000 && alt.empty(); ++k )
			if( !FileThere( ShowFolder( app ) + "\\" + name + " " + std::to_string( k ) + ".lightstage" ) ) alt = name + " " + std::to_string( k );
		Fail( "file_exists", "\"" + name + ".lightstage\" already exists and is another show; free name: \"" + alt + "\"" );
	}
	const std::string backup = same ? BackupShowFile( target ) : std::string();
	if( !app.SaveShow( target ) ) Fail( "internal", "saving failed: " + app.status );
	return SavedJson( app, backup );
}
Json ShowBackups( ApiCtx& c, const Json& )
{
	Json a = Json::Arr();
	if( !c.app.show.path.empty() )
		for( auto& f : BackupsOf( c.app.show.path ) ) a.Push( f );
	Json r = Json::Obj();
	r.Set( "backups", a );//oldest first; open one in LightStage: File > Open
	return r;
}

//---------------------------------------------------------------- 3D view: camera, picture for the AI to check its work
std::string Base64( const std::vector< uint8_t >& d )
{
	static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string r;
	r.reserve( ( d.size() + 2 ) / 3 * 4 );
	for( size_t i = 0; i < d.size(); i += 3 )
	{
		const uint32_t v = ( (uint32_t)d[ i ] << 16 ) | ( i + 1 < d.size() ? (uint32_t)d[ i + 1 ] << 8 : 0 ) | ( i + 2 < d.size() ? d[ i + 2 ] : 0 );
		r += t[ ( v >> 18 ) & 63 ];
		r += t[ ( v >> 12 ) & 63 ];
		r += i + 1 < d.size() ? t[ ( v >> 6 ) & 63 ] : '=';
		r += i + 2 < d.size() ? t[ v & 63 ] : '=';
	}
	return r;
}
Json CamJson( const Camera& c )
{
	Json r = Json::Obj();
	r.Set( "target", Vec( c.target ) );
	r.Set( "yaw", R3( c.yaw ) );
	r.Set( "pitch", R3( c.pitch ) );
	r.Set( "dist", R3( c.dist ) );
	r.Set( "eye", Vec( c.Eye() ) );
	return r;
}
Json ViewFocus( ApiCtx& c, const Json& args )
{
	App& app  = c.app;
	Camera cm = app.cam;
	if( Arg( args, "id", false ) || Arg( args, "ids", false ) )
	{
		//middle of the fixtures, far enough away to see them all
		const std::vector< int > ids = ArgIds( app.show, args );
		V3 lo( 1e9f, 1e9f, 1e9f ), hi( -1e9f, -1e9f, -1e9f );
		for( int id : ids )
		{
			const V3 p = app.show.FindFixture( id )->pos;
			lo         = MinV( lo, p );
			hi         = MaxV( hi, p );
		}
		cm.target = ( lo + hi ) * 0.5f;
		cm.dist   = Clamp( Len( hi - lo ) * 1.4f + 4.0f, 4.0f, 80.0f );
	}
	ArgVec( args, "target", false, cm.target );
	cm.yaw   = (float)ArgNum( args, "yaw", false, cm.yaw, -360, 360 );
	cm.pitch = (float)ArgNum( args, "pitch", false, cm.pitch, -89, 89 );
	cm.dist  = (float)ArgNum( args, "dist", false, cm.dist, 1, 200 );
	app.cam  = cm;
	return CamJson( cm );
}
static void JpgOut( void* ctx, void* data, int size )
{
	auto* v = (std::vector< uint8_t >*)ctx;
	v->insert( v->end(), (uint8_t*)data, (uint8_t*)data + size );
}
Json ViewScreenshot( ApiCtx& c, const Json& args )
{
	App& app    = c.app;
	const int w = ArgInt( args, "width", false, 960 );
	if( w < 160 || w > 1600 ) Fail( "bad_args", "width must be 160..1600" );
	const int h = ArgInt( args, "height", false, w * 9 / 16 );
	if( h < 90 || h > 1200 ) Fail( "bad_args", "height must be 90..1200" );
	app.RenderViewport( w, h );
	std::vector< uint8_t > px;
	int W = 0, H = 0;
	if( !app.ren.ReadOutput( px, W, H ) || W <= 0 || H <= 0 ) Fail( "internal", "the 3D view could not be read" );
	std::vector< uint8_t > rgb( (size_t)W * H * 3 );
	for( size_t i = 0, k = 0; i + 3 < px.size() && k + 2 < rgb.size(); i += 4, k += 3 )
	{
		rgb[ k ]     = px[ i ];
		rgb[ k + 1 ] = px[ i + 1 ];
		rgb[ k + 2 ] = px[ i + 2 ];
	}
	std::vector< uint8_t > jpg;
	if( !stbi_write_jpg_to_func( JpgOut, &jpg, W, H, 3, rgb.data(), 85 ) ) Fail( "internal", "JPEG encoding failed" );
	Json r = Json::Obj();
	r.Set( "mimeType", "image/jpeg" );
	r.Set( "width", W );
	r.Set( "height", H );
	r.Set( "camera", CamJson( app.cam ) );
	r.Set( "image", Base64( jpg ) );
	return r;
}

//---------------------------------------------------------------- undo / redo
Json UndoCmd( ApiCtx& c, const Json& )
{
	c.app.UndoTick( true );//a change still pending counts as a step
	const bool could = c.app.CanUndo();
	c.app.Undo();
	Json r = Json::Obj();
	r.Set( "undone", could );
	r.Set( "undoLeft", (int)c.app.UndoCount() );
	return r;
}
Json RedoCmd( ApiCtx& c, const Json& )
{
	c.app.UndoTick( true );//a pending change makes a new step (and empties the redo list)
	const bool could = c.app.CanRedo();
	c.app.Redo();
	Json r = Json::Obj();
	r.Set( "redone", could );
	r.Set( "redoLeft", (int)c.app.RedoCount() );
	return r;
}

//---------------------------------------------------------------- table
std::vector< ApiCmd > Build()
{
	std::vector< ApiCmd > v;
	auto add = [ & ]( const char* name, const char* sum, Json params, bool changes, bool live, decltype( ApiCmd::run ) fn, bool undoCmd = false ) {
		ApiCmd c;
		c.name    = name;
		c.summary = sum;
		c.params  = std::move( params );
		c.changes = changes;
		c.live    = live;
		c.undoCmd = undoCmd;
		c.run     = std::move( fn );
		v.push_back( std::move( c ) );
	};
	add( "show.get",
	     "Overview of the open show: universes, fixtures (id, type, mode, DMX address, position in metres, mount), trusses, stands, groups, palettes, snapshots and cues. Call this first.",
	     Schema( { { "parts", StrArray( "Only these sections: universes, fixtures, trusses, stands, groups, palettes, snapshots, cues (default all)" ) } } ),
	     false, false, ShowGet );
	add( "fixture.get", "One fixture in detail: type, mode, address, position, and its attributes with the current programmer value 0..1.",
	     Schema( { { "id", Prop( "integer", "Fixture id from show.get" ) } }, { "id" } ), false, false, FixtureGet );
	add( "library.search", "Search the fixture library (manufacturer / model words). Returns defId and modes with channel counts for patching.",
	     Schema( { { "query", Prop( "string", "Words that must all match, e.g. \"robe spiider\" or \"par rgbw\"" ) },
	               { "kind", Prop( "string", "Only this kind: PAR, Moving Head, Scanner, Bar, Strobe, Blinder, Hazer, Dimmer, Wash, Laser, Generic" ) },
	               { "limit", Prop( "integer", "Maximum results, 1..50 (default 20)" ) } },
	             { "query" } ),
	     false, false, LibrarySearch );
	add( "library.get", "One fixture type with all modes and their channel lists.",
	     Schema( { { "defId", Prop( "string", "Fixture type id from library.search" ) } }, { "defId" } ), false, false, LibraryGet );
	//---- patch
	{
		Json placement = Prop( "object", "Where the fixtures go (default {\"type\":\"front\"}). type: \"front\" / \"back\" (row on the stage floor, optional spacing in m), "
		                                 "\"line\" (from, to: [x,y,z]), \"arc\" (center [x,y,z], radius, fromDeg, toDeg; 0 deg = towards the audience, 90 = +x), "
		                                 "\"points\" (points: one [x,y,z] per fixture), \"truss\" (truss: index, spread along it and mounted), \"stand\" (stand: index; omitted = a new stand per fixture)" );
		add( "patch.add", ( std::string( "Add fixtures of one type: DMX addresses (first free ones, or from 'address' on; a full universe continues in the next), position, mount. " ) + kCoords ).c_str(),
		     Schema( { { "defId", Prop( "string", "Fixture type from library.search" ) },
		               { "mode", ModeProp( "Mode name or index (default 0); library.get lists them" ) },
		               { "count", Prop( "integer", "Number of fixtures 1..200 (default 1, or the number of placement points)" ) },
		               { "universe", Prop( "integer", "Universe 1..64 (default 1; created if missing)" ) },
		               { "address", Prop( "integer", "DMX start address of the first fixture (default: first free)" ) },
		               { "name", Prop( "string", "Name; '#' becomes the number 1..count, e.g. \"Spot #\"" ) },
		               { "rot", Prop( "array", "Rotation [x,y,z] degrees for all (default: hanging fixtures point down, floor fixtures up)" ) },
		               { "placement", placement } },
		             { "defId" } ),
		     true, false, PatchAdd );
	}
	add( "patch.update", ( std::string( "Change fixtures: name ('#' = number), mode, universe, address (one fixture), pos (one fixture), offset (move several), rot, invertPan, invertTilt, mount (\"free\", \"truss <index>\", \"stand <index>\"). Overlapping addresses are refused with the next free one. DMX values move with the address. " ) + kCoords ).c_str(),
	     Schema( { { "id", Prop( "integer", "One fixture" ) },
	               { "ids", Prop( "array", "Several fixtures (array of ids)" ) },
	               { "name", Prop( "string", "New name" ) },
	               { "mode", ModeProp( "Mode name or index" ) },
	               { "universe", Prop( "integer", "Universe 1..64" ) },
	               { "address", Prop( "integer", "DMX start address 1..512 (one fixture only)" ) },
	               { "pos", Prop( "array", "[x,y,z] metres (one fixture only)" ) },
	               { "offset", Prop( "array", "[dx,dy,dz] metres added to the position" ) },
	               { "rot", Prop( "array", "[x,y,z] degrees" ) },
	               { "invertPan", Prop( "boolean", "Invert pan" ) },
	               { "invertTilt", Prop( "boolean", "Invert tilt" ) },
	               { "mount", Prop( "string", "\"free\", \"truss <index>\" (hangs it under the truss if far away) or \"stand <index>\" (on top, spread on the T-bar)" ) } } ),
	     true, false, PatchUpdate );
	add( "patch.remove", "Delete fixtures. A stand that carried only these fixtures is removed too.",
	     Schema( { { "id", Prop( "integer", "One fixture" ) }, { "ids", Prop( "array", "Several fixtures" ) } } ), true, false, PatchRemove );
	add( "patch.readdress", "Give fixtures new DMX addresses one after the other, in the order of 'ids', from 'start' on; addresses of other fixtures are skipped. DMX values and channel mappings move along.",
	     Schema( { { "ids", Prop( "array", "Fixtures in address order" ) },
	               { "universe", Prop( "integer", "Target universe (default: that of the first fixture)" ) },
	               { "start", Prop( "integer", "First address (default 1)" ) } },
	             { "ids" } ),
	     true, false, PatchReaddress );
	add( "universe.add", "Add the next DMX universe.", Schema( { { "name", Prop( "string", "Name (optional)" ) } } ), true, false, UniverseAdd );
	//---- stage
	add( "stage.get", ( std::string( "Stage size, deck height (stage floor level), back wall, haze, environment. " ) + kCoords ).c_str(), Schema( {} ), false, false, StageGet );
	add( "stage.set", "Change the stage: width, depth, deck (bool), deckHeight, backWall (bool), wallHeight (metres), haze 0..1, environment (\"hall\" / \"outdoor\").",
	     Schema( { { "width", Prop( "number", "2..80 m" ) },
	               { "depth", Prop( "number", "2..60 m" ) },
	               { "deck", Prop( "boolean", "Raised stage deck" ) },
	               { "deckHeight", Prop( "number", "0..4 m" ) },
	               { "backWall", Prop( "boolean", "Back wall" ) },
	               { "wallHeight", Prop( "number", "2..40 m" ) },
	               { "haze", Prop( "number", "Base haze 0..1" ) },
	               { "environment", Prop( "string", "hall or outdoor" ) } } ),
	     true, false, StageSet );
	add( "truss.add", ( std::string( "Add a straight truss from a to b (e.g. a=[-5,6,0], b=[5,6,0] is 10 m wide, 6 m high over the stage centre). " ) + kCoords ).c_str(),
	     Schema( { { "a", Prop( "array", "One end [x,y,z]" ) }, { "b", Prop( "array", "Other end [x,y,z]" ) }, { "size", Prop( "number", "Cross section 0.1..1 m (default 0.29)" ) } }, { "a", "b" } ),
	     true, false, TrussAdd );
	add( "truss.update", "Move / resize a truss; mounted fixtures move with it.",
	     Schema( { { "index", Prop( "integer", "Truss index" ) }, { "a", Prop( "array", "[x,y,z]" ) }, { "b", Prop( "array", "[x,y,z]" ) }, { "size", Prop( "number", "0.1..1 m" ) } }, { "index" } ),
	     true, false, TrussUpdate );
	add( "truss.remove", "Delete a truss; its fixtures stay where they are (free). Later truss indices shift down by one.",
	     Schema( { { "index", Prop( "integer", "Truss index" ) } }, { "index" } ), true, false, TrussRemove );
	add( "stand.add", "Add a tripod stand: pos [x,y,z] on the floor (default: free spot beside the stage), height (top above pos.y), yaw (degrees; default towards the stage centre), bar (T-bar width, 0 = single spigot).",
	     Schema( { { "pos", Prop( "array", "[x,y,z]" ) }, { "height", Prop( "number", "0.3..12 m (default 2.5)" ) }, { "yaw", Prop( "number", "Degrees" ) }, { "bar", Prop( "number", "0..6 m" ) } } ),
	     true, false, StandAdd );
	add( "stand.update", "Change a stand; fixtures on it move with it.",
	     Schema( { { "index", Prop( "integer", "Stand index" ) }, { "pos", Prop( "array", "[x,y,z]" ) }, { "height", Prop( "number", "0.3..12 m" ) }, { "yaw", Prop( "number", "Degrees" ) }, { "bar", Prop( "number", "0..6 m" ) } }, { "index" } ),
	     true, false, StandUpdate );
	add( "stand.remove", "Delete a stand; its fixtures stay where they are (free). Later stand indices shift down by one.",
	     Schema( { { "index", Prop( "integer", "Stand index" ) } }, { "index" } ), true, false, StandRemove );
	add( "mount.auto", "Attach free fixtures that are close to a truss to that truss.",
	     Schema( { { "maxDist", Prop( "number", "Maximum distance in metres (default 0.7)" ) } } ), true, false, MountAuto );
	//---- programmer (values are live: no undo step; with DMX output running they need "AI may switch live")
	{
		Json targets = Prop( "array", "Fixture ids (default: all fixtures)" );
		auto withTargets = [ & ]( std::initializer_list< std::pair< const char*, Json > > more, std::initializer_list< const char* > req = {} ) {
			Json s = Schema( more, req );
			Json p = s[ "properties" ];
			p.Set( "id", Prop( "integer", "One fixture" ) );
			p.Set( "ids", targets );
			p.Set( "group", Prop( "integer", "All fixtures of this group (index)" ) );
			s.Set( "properties", p );
			return s;
		};
		add( "programmer.set", "Set programmer values of fixtures (what record / snapshots take): dimmer 0..1, color ([r,g,b] 0..1 or \"#rrggbb\", mixes RGB/W/A/L, CMY or the colour wheel), kelvin, pan_deg / tilt_deg (from the centre), attrs {\"zoom\":0.5,\"gobo\":0.2,...} 0..1. Fixtures without an attribute are listed in 'skipped'.",
		     withTargets( { { "dimmer", Prop( "number", "0..1" ) },
		                    { "color", Prop( "array", "[r,g,b] 0..1 or \"#rrggbb\"" ) },
		                    { "kelvin", Prop( "number", "Colour temperature 1000..20000 K (fixtures with CTO or warm + cold white)" ) },
		                    { "pan_deg", Prop( "number", "Pan in degrees from the centre" ) },
		                    { "tilt_deg", Prop( "number", "Tilt in degrees from the centre" ) },
		                    { "attrs", Prop( "object", "Other attributes by name (fixture.get lists them), 0..1" ) } } ),
		     false, false, ProgrammerSet );
		ApiCmd& ps = v.back();
		ps.liveIfOutput = true;
		add( "programmer.home", "Home position: pan / tilt centre, shutter open, dimmer 0.", withTargets( {} ), false, false, ProgrammerHome );
		v.back().liveIfOutput = true;
		add( "fixture.aim", ( std::string( "Point moving heads at a spot (sets pan / tilt). " ) + kCoords ).c_str(), withTargets( { { "target", Prop( "array", "[x,y,z] metres" ) } }, { "target" } ), false, false, FixtureAim );
		v.back().liveIfOutput = true;
		add( "palette.apply", "Put a palette into the programmer of fixtures (default all that fit).", withTargets( { { "uid", Prop( "integer", "Palette uid" ) } }, { "uid" } ), false, false, PaletteApply );
		v.back().liveIfOutput = true;
	}
	//---- groups
	add( "group.add", "Create a group fader: name, ids, kind \"attribute\" (attr, default dimmer) or \"color\", mode \"programmer\" (writes the value into the fixtures) or \"submaster\" (dimmer only, scales the finished output).",
	     Schema( { { "name", Prop( "string", "Name" ) }, { "ids", Prop( "array", "Fixture ids" ) }, { "kind", Prop( "string", "attribute or color" ) },
	               { "attr", Prop( "string", "Attribute for kind attribute (dimmer, zoom, ...)" ) }, { "mode", Prop( "string", "programmer or submaster" ) } },
	             { "name", "ids" } ),
	     true, false, GroupAdd );
	add( "group.update", "Change a group: name, ids, kind, attr, mode.",
	     Schema( { { "index", Prop( "integer", "Group index" ) }, { "name", Prop( "string", "Name" ) }, { "ids", Prop( "array", "Fixture ids" ) }, { "kind", Prop( "string", "attribute or color" ) },
	               { "attr", Prop( "string", "Attribute" ) }, { "mode", Prop( "string", "programmer or submaster" ) } },
	             { "index" } ),
	     true, false, GroupUpdate );
	add( "group.remove", "Delete a group. Later group indices shift down by one.", Schema( { { "index", Prop( "integer", "Group index" ) } }, { "index" } ), true, false, GroupRemove );
	add( "group.set", "Move a group fader: value 0..1 (colour groups: brightness), hue and sat 0..1 for colour groups. Live.",
	     Schema( { { "index", Prop( "integer", "Group index" ) }, { "value", Prop( "number", "0..1" ) }, { "hue", Prop( "number", "0..1" ) }, { "sat", Prop( "number", "0..1" ) } }, { "index" } ),
	     false, true, GroupSet );
	//---- palettes
	add( "palette.add", "Create a palette: kind \"color\" with color, or kind \"position\" from the current pan / tilt of the fixtures in ids (aim them first). Snapshots remember palette values: changing the palette later changes them too.",
	     Schema( { { "name", Prop( "string", "Name" ) }, { "kind", Prop( "string", "color (default) or position" ) }, { "color", Prop( "array", "[r,g,b] 0..1 or \"#rrggbb\"" ) }, { "ids", Prop( "array", "Fixtures (position palettes)" ) } }, { "name" } ),
	     true, false, PaletteAdd );
	add( "palette.update", "Change a palette (name, color); snapshots and fixtures that use it follow.",
	     Schema( { { "uid", Prop( "integer", "Palette uid" ) }, { "name", Prop( "string", "Name" ) }, { "color", Prop( "array", "[r,g,b] 0..1 or \"#rrggbb\"" ) } }, { "uid" } ),
	     true, false, PaletteUpdate );
	add( "palette.remove", "Delete a palette (snapshot values stay as they are).", Schema( { { "uid", Prop( "integer", "Palette uid" ) } }, { "uid" } ), true, false, PaletteRemove );
	//---- snapshots
	add( "snapshot.record", "Record the current programmer values (incl. running snapshots) of fixtures as a snapshot (a look / scene): name, ids (default all), fade seconds, master 0..1, withEffects (default true).",
	     Schema( { { "name", Prop( "string", "Name" ) }, { "ids", Prop( "array", "Fixture ids (default all)" ) }, { "fade", Prop( "number", "Fade in / out seconds (default 1)" ) },
	               { "master", Prop( "number", "Strength 0..1" ) }, { "withEffects", Prop( "boolean", "Remember which effects run" ) }, { "withProjectors", Prop( "boolean", "Also projectors" ) } },
	             { "name" } ),
	     true, false, SnapshotRecord );
	add( "snapshot.update", "Change a snapshot: name, fade, master; recapture = record its fixtures again (or the fixtures in ids).",
	     Schema( { { "uid", Prop( "integer", "Snapshot uid" ) }, { "name", Prop( "string", "Name" ) }, { "fade", Prop( "number", "Seconds" ) }, { "master", Prop( "number", "0..1" ) },
	               { "recapture", Prop( "boolean", "Take the current values again" ) }, { "ids", Prop( "array", "Fixtures for recapture" ) } },
	             { "uid" } ),
	     true, false, SnapshotUpdate );
	add( "snapshot.remove", "Delete a snapshot. Cues that used it then only release.", Schema( { { "uid", Prop( "integer", "Snapshot uid" ) } }, { "uid" } ), true, false, SnapshotRemove );
	add( "snapshot.recall", "Start (fade in) a snapshot. keepOthers: older snapshots with the same fixtures stay on. Live.",
	     Schema( { { "uid", Prop( "integer", "Snapshot uid" ) }, { "keepOthers", Prop( "boolean", "Keep older snapshots" ) } }, { "uid" } ), false, true, SnapshotRecall );
	add( "snapshot.release", "Fade out one snapshot (uid) or all. Live.", Schema( { { "uid", Prop( "integer", "Snapshot uid (default: all)" ) } } ), false, true, SnapshotRelease );
	//---- cue list
	{
		auto cueProps = [ & ]( bool withIndex, bool required ) {
			Json s = Schema( { { "snapshot", Prop( "integer", "Snapshot uid" ) }, { "name", Prop( "string", "Name (default: the snapshot's)" ) },
			                   { "fade", Prop( "number", "Fade seconds (-1 = the snapshot's own)" ) }, { "trigger", Prop( "string", "go, follow (after the previous cue + wait) or timecode" ) },
			                   { "wait", Prop( "number", "follow: seconds after the previous cue has faded in" ) }, { "timecode", Prop( "number", "timecode: seconds" ) },
			                   { "release", Prop( "boolean", "Release the snapshots of the other cues (default true)" ) } } );
			Json p = s[ "properties" ];
			p.Set( "index", Prop( "integer", withIndex ? "Cue index" : "Insert position (default: end)" ) );
			s.Set( "properties", p );
			Json r = Json::Arr();
			r.Push( required ? "index" : "snapshot" );
			s.Set( "required", r );
			return s;
		};
		add( "cue.add", "Add a cue to the cue list (a snapshot with fade and trigger).", cueProps( false, false ), true, false, CueAdd );
		add( "cue.update", "Change a cue.", cueProps( true, true ), true, false, CueUpdate );
	}
	add( "cue.remove", "Delete a cue.", Schema( { { "index", Prop( "integer", "Cue index" ) } }, { "index" } ), true, false, CueRemove );
	add( "cue.move", "Move a cue to another place in the list.", Schema( { { "index", Prop( "integer", "Cue index" ) }, { "to", Prop( "integer", "New index" ) } }, { "index", "to" } ), true, false, CueMove );
	add( "cue.go", "GO: the next cue, or the cue at index. Live.", Schema( { { "index", Prop( "integer", "Jump to this cue (default: next)" ) } } ), false, true, CueGo );
	add( "cue.back", "Back to the previous cue. Live.", Schema( {} ), false, true, CueBack );
	add( "cue.stop", "Stop the cue list: release its snapshots. Live.", Schema( {} ), false, true, CueStop );
	//---- master
	add( "master.set", "Grand master 0..10 (1 = 100 %). Live.", Schema( { { "value", Prop( "number", "0..10" ) } }, { "value" } ), false, true, MasterSet );
	add( "blackout", "Blackout on (master 0) or off (master back to the value before). Live.", Schema( { { "on", Prop( "boolean", "true = blackout" ) } }, { "on" } ), false, true, Blackout );
	//---- saving
	add( "show.save", "Save the open show into its file. The previous file is copied to _ki_backup next to it first (newest 20 kept). An unnamed show needs show.save_as.", Schema( {} ), false, false, ShowSave );
	add( "show.save_as", "Save the show under a new name in the folder of the open show (unnamed show: the Shows folder next to LightStage). Only a name, no folder; an existing other file is never overwritten.",
	     Schema( { { "name", Prop( "string", "File name without folder, e.g. \"Clubnacht\"" ) } }, { "name" } ), false, false, ShowSaveAs );
	add( "show.backups", "List the AI backups of the open show (oldest first). They can be opened in LightStage with File > Open.", Schema( {} ), false, false, ShowBackups );
	//---- 3D view
	add( "view.focus", ( std::string( "Turn the 3D view camera: frame fixtures (ids), or set target [x,y,z], yaw (degrees around the vertical; 0 = from the audience), pitch (degrees, up = positive), dist (metres). " ) + kCoords ).c_str(),
	     Schema( { { "ids", Prop( "array", "Fixtures to frame" ) }, { "target", Prop( "array", "Point the camera looks at" ) }, { "yaw", Prop( "number", "-360..360" ) },
	               { "pitch", Prop( "number", "-89..89" ) }, { "dist", Prop( "number", "1..200 m" ) } } ),
	     false, false, ViewFocus );
	add( "view.screenshot", "A JPEG picture of the 3D visualizer from the current camera (view.focus), with beams, haze and colours as they are now. Use it to check your work.",
	     Schema( { { "width", Prop( "integer", "160..1600 (default 960)" ) }, { "height", Prop( "integer", "90..1200 (default width * 9/16)" ) } } ), false, false, ViewScreenshot );
	add( "undo", "Undo the last change of the show set-up (same as Ctrl+Z). Live values are not affected.", Schema( {} ), false, false, UndoCmd, true );
	add( "redo", "Redo the last undone change (same as Ctrl+Y).", Schema( {} ), false, false, RedoCmd, true );
	return v;
}

Json ErrJson( const std::string& code, const std::string& msg )
{
	Json e = Json::Obj();
	e.Set( "code", code );
	e.Set( "message", msg );
	Json r = Json::Obj();
	r.Set( "ok", false );
	r.Set( "error", e );
	return r;
}

//runs one command without the undo frame; throws ApiError
Json RunRaw( ApiCtx& ctx, const ApiCmd& c, const Json& args )
{
	if( !args.IsNull() && !args.IsObj() ) Fail( "bad_args", "'args' must be an object" );
	if( ( c.live || ( c.liveIfOutput && OutputOn( ctx.app ) ) ) && !ctx.app.apiLive )
		Fail( "live_disabled", std::string( c.live ? "This command changes the stage at once" : "DMX output is running, so programmer values reach the stage" ) +
		                           ": switched off in LightStage (tab Output / Interface, section AI / remote API: \"AI may switch live\")" );
	static const Json kEmpty = Json::Obj();
	return c.run( ctx, args.IsObj() ? args : kEmpty );
}
//one undo step named "KI: <label>" for what the command(s) changed; status line says the same
void CommitStep( App& app, const std::string& label )
{
	const std::string l = std::string( L( "KI: " ) ) + label;
	const size_t n0     = app.UndoCount();
	app.UndoSetLabel( l );
	app.UndoMarkUser();
	app.UndoTick( true );
	app.UndoSetLabel( "" );//nothing changed: no step, the label must not stick to a later UI change
	if( app.UndoCount() != n0 || app.UndoLabel() == l ) app.SetStatus( l );//refused commands change nothing: no message
}
}//namespace

//================================================================ public
const std::vector< ApiCmd >& ApiCommands()
{
	static const std::vector< ApiCmd > v = Build();
	return v;
}

const ApiCmd* ApiFind( const std::string& name )
{
	for( auto& c : ApiCommands() )
		if( c.name == name ) return &c;
	return nullptr;
}

Json ApiCommandList()
{
	Json a = Json::Arr();
	for( auto& c : ApiCommands() )
	{
		Json j = Json::Obj();
		j.Set( "name", c.name );
		j.Set( "summary", c.summary );
		j.Set( "params", c.params );
		j.Set( "changes", c.changes );
		j.Set( "live", c.live );
		if( c.liveIfOutput ) j.Set( "liveIfOutput", true );
		a.Push( j );
	}
	Json r = Json::Obj();
	r.Set( "protocol", 1 );
	r.Set( "commands", a );
	return r;
}

Json ApiCall( App& app, const std::string& cmd, const Json& args, const std::string& client )
{
	const ApiCmd* c = ApiFind( cmd );
	if( !c ) return ErrJson( "unknown_command", "unknown command '" + cmd + "' (GET /api/v1/commands lists them)" );
	if( c->changes ) app.UndoTick( true );//a change still pending in the UI is a step of its own
	Json r;
	ApiCtx ctx{ app, client, "" };
	try
	{
		Json res = RunRaw( ctx, *c, args );
		r        = Json::Obj();
		r.Set( "ok", true );
		r.Set( "result", res );
	}
	catch( const ApiError& e )
	{
		r = ErrJson( e.code, e.message );
	}
	catch( const std::exception& e )
	{
		r = ErrJson( "internal", e.what() );
	}
	if( c->changes )
	{
		//whatever the command changed (also before an error) is one undo step
		CommitStep( app, ctx.label.empty() ? cmd : ctx.label );
	}
	app.ApiLog( client, cmd, r[ "ok" ].B() ? "ok" : r[ "error" ][ "code" ].Str() );
	return r;
}

Json ApiBatch( App& app, const Json& calls, const std::string& label, const std::string& client )
{
	if( !calls.IsArr() || calls.a.empty() ) return ErrJson( "bad_args", "'calls' must be a non-empty array" );
	if( calls.a.size() > 200 ) return ErrJson( "bad_args", "at most 200 calls per batch" );
	//check all names first: a typo must not leave half a batch behind
	bool changes = false;
	for( size_t i = 0; i < calls.a.size(); ++i )
	{
		const Json& q   = calls.a[ i ];
		const ApiCmd* c = ApiFind( q[ "cmd" ].Str() );
		if( !c ) return ErrJson( "unknown_command", "call " + std::to_string( i ) + ": unknown command '" + q[ "cmd" ].Str() + "'" );
		if( c->undoCmd ) return ErrJson( "bad_args", "call " + std::to_string( i ) + ": undo / redo cannot be part of a batch" );
		changes |= c->changes;
	}
	if( changes ) app.UndoTick( true );
	Json results = Json::Arr();
	Json err;
	int done = 0;
	std::vector< std::string > labels;
	for( auto& q : calls.a )
	{
		const ApiCmd* c = ApiFind( q[ "cmd" ].Str() );
		ApiCtx ctx{ app, client, "" };
		try
		{
			results.Push( RunRaw( ctx, *c, q[ "args" ] ) );
			++done;
			if( !ctx.label.empty() ) labels.push_back( ctx.label );
		}
		catch( const ApiError& e )
		{
			err = ErrJson( e.code, "call " + std::to_string( done ) + " (" + c->name + "): " + e.message )[ "error" ];
			break;
		}
		catch( const std::exception& e )
		{
			err = ErrJson( "internal", "call " + std::to_string( done ) + " (" + c->name + "): " + e.what() )[ "error" ];
			break;
		}
	}
	if( changes )
	{
		//the caller's label, else what the commands did ("3× PAR hinzugefügt, Traverse hinzugefügt")
		std::string l = label;
		if( l.empty() )
			for( auto& x : labels ) l += ( l.empty() ? "" : ", " ) + x;
		if( l.size() > 80 )
		{
			size_t k = 77;
			while( k > 0 && ( (unsigned char)l[ k ] & 0xC0 ) == 0x80 ) --k;//not inside a UTF-8 character
			l = l.substr( 0, k ) + "...";
		}
		CommitStep( app, l.empty() ? std::string( "batch" ) : l );
	}
	Json r = Json::Obj();
	r.Set( "ok", err.IsNull() );
	r.Set( "done", done );
	r.Set( "results", results );
	if( !err.IsNull() ) r.Set( "error", err );
	app.ApiLog( client, "batch (" + std::to_string( calls.a.size() ) + ")", err.IsNull() ? "ok" : err[ "code" ].Str() );
	return r;
}

Json ApiHandle( App& app, const std::string& path, const Json& body, const std::string& client )
{
	if( !body.IsObj() ) return ErrJson( "bad_args", "request body must be a JSON object" );
	if( path == "/api/v1/call" ) return ApiCall( app, body[ "cmd" ].Str(), body[ "args" ], client );
	if( path == "/api/v1/batch" ) return ApiBatch( app, body[ "calls" ], body[ "label" ].Str(), client );
	return ErrJson( "not_found", "unknown path " + path );
}

std::string ApiNewToken()
{
	std::random_device rd;//MSVC: rand_s (RtlGenRandom), libstdc++: /dev/urandom
	static const char* hex = "0123456789abcdef";
	std::string t;
	for( int i = 0; i < 4; ++i )
	{
		uint32_t v = rd();
		for( int k = 0; k < 8; ++k, v >>= 4 ) t += hex[ v & 15 ];
	}
	return t;
}
}//namespace ls
