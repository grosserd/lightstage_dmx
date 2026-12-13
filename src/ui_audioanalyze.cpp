// LightStage 2.4: audio analyzer window - a range of the timeline's audio track is analysed (level, bands, hits,
// brightness) and written as keys into time lanes of the selected lamps or of a track (several channels at once).
#include "app.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>

namespace ls
{
namespace
{
std::string Tm( double s )
{
	char b[ 32 ];
	if( s < 0 ) s = 0;
	snprintf( b, sizeof( b ), "%d:%05.2f", (int)( s / 60 ), fmod( s, 60.0 ) );
	return b;
}
bool SameIds( std::vector< int > a, std::vector< int > b )
{
	std::sort( a.begin(), a.end() );
	std::sort( b.begin(), b.end() );
	return a == b;
}
}

const TlTrack* App::AudioTrack() const
{
	for( auto& t : show.tl.tracks )
		if( t.kind == TlTrackKind::Audio ) return &t;
	return nullptr;
}

void App::AudioAnalyzeOpen( double a, double b )
{
	const TlTrack* at = AudioTrack();
	if( !at ) return;
	if( a >= b )
	{
		a = at->offset;
		b = at->offset + ( tlAudioData_ && tlAudioFile_ == at->file ? tlAudioData_->Seconds() : show.tl.length );
	}
	aa_.a      = std::max( 0.0, a );
	aa_.b      = b;
	aa_.open   = true;
	aa_.page   = 0;
	aa_.status.clear();
}

int App::AudioAnalyzeApply()
{
	Timeline& tl      = show.tl;
	const TlTrack* at = AudioTrack();
	if( !at || aa_.curve.empty() ) return -1;
	const double off = at->offset;
	uint32_t uid     = 0;
	if( aa_.target == 0 )
	{
		if( sel.empty() ) return -1;
		for( auto& t : tl.tracks )
			if( t.kind == TlTrackKind::Fixtures && SameIds( t.fixtures, sel ) ) { uid = t.uid; break; }
		if( !uid ) uid = AddTimelineTrack( sel, Attr::None, false );
	}
	else
		uid = aa_.track;
	TlTrack* t = tl.Find( uid );
	if( !t ) return -1;
	int keys = 0, lanes = 0;
	for( auto& c : aa_.chans )
	{
		if( !c.on ) continue;
		int li = -1;
		if( c.kind == TlLaneKind::Dmx ) li = c.lane < (int)t->lanes.size() ? c.lane : -1;
		else
		{
			for( int i = 0; i < (int)t->lanes.size(); ++i )
				if( t->lanes[ i ].kind == c.kind && ( c.kind != TlLaneKind::Attr || t->lanes[ i ].attr == c.attr ) ) li = i;
			if( li < 0 )
			{
				TlLane l;
				l.kind = c.kind;
				l.attr = c.kind == TlLaneKind::Attr ? c.attr : Attr::None;
				t->lanes.push_back( l );
				li = (int)t->lanes.size() - 1;
			}
		}
		if( li < 0 ) continue;
		TlLane& l = t->lanes[ li ];
		std::vector< std::pair< double, V3 > > pts;
		pts.reserve( aa_.curve.size() );
		for( size_t i = 0; i < aa_.curve.size(); ++i )
		{
			const double tt = aa_.fr.t0 + i * aa_.fr.step + off;
			if( tt < 0 ) continue;
			const float v = aa_.curve[ i ];
			if( c.kind == TlLaneKind::Color ) pts.push_back( { tt, c.cLo + ( c.cHi - c.cLo ) * v } );
			else pts.push_back( { tt, V3( c.lo + ( c.hi - c.lo ) * v, 0, 0 ) } );
		}
		//the tolerance is relative to the channel's span (quiet -> loud), so every channel gets about as many keys as estimated
		const float span = c.kind == TlLaneKind::Color ? std::max( { fabsf( c.cHi.x - c.cLo.x ), fabsf( c.cHi.y - c.cLo.y ), fabsf( c.cHi.z - c.cLo.z ) } ) : fabsf( c.hi - c.lo );
		keys += TlWriteCurve( l, pts, aa_.mix, aa_.eps * std::max( 0.05f, span ) );
		if( aa_.dist == 1 && t->kind == TlTrackKind::Fixtures )
		{
			l.fanTime  = aa_.fanTime;
			l.fanOrder = aa_.fanOrder;
		}
		++lanes;
	}
	if( !lanes ) return -1;
	t->open      = true;
	tlSelTrack_  = t->uid;
	tlScrollTo_  = t->uid;
	show.dirty   = true;
	undoTouched_ = true;
	UndoSetLabel( L( "Audio-Analyse in Keys" ) );
	char b[ 200 ];
	snprintf( b, sizeof( b ), L( "%d Keys geschrieben (%d Lane(s), %s)" ), keys, lanes, t->name.c_str() );
	aa_.status = b;
	SetStatus( b );
	return keys;
}

void App::AudioAnalyzeDemo( int page )
{
	AudioAnalyzeOpen( 0, 0 );
	aa_.page = page > 0 ? 1 : 0;
	aa_.autoApply = page > 1;
	aa_.autoClose = page > 2;
	if( page > 0 && sel.empty() )
		for( auto& f : show.fixtures )
			if( (int)sel.size() < 4 ) sel.push_back( f.id );
}

void App::AudioAnalyzeWindow()
{
	if( !aa_.open ) return;
	const TlTrack* at = AudioTrack();
	const bool haveData = at && tlAudioData_ && tlAudioFile_ == at->file;
	ImGui::SetNextWindowSize( ImVec2( 620 * ui, 0 ), ImGuiCond_FirstUseEver );
	if( !ImGui::Begin( L( "Audio analysieren###audioana" ), &aa_.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize ) )
	{
		ImGui::End();
		return;
	}
	if( !haveData )
	{
		ImGui::TextDisabled( "%s", L( "Keine Audiodatei geladen (Audiospur der Time Line)." ) );
		ImGui::End();
		return;
	}
	Timeline& tl     = show.tl;
	const double off = at->offset, flen = tlAudioData_->Seconds();
	//---- range
	const double fA = std::max( off, 0.0 ), fB = off + flen;
	aa_.a = std::max( fA, std::min( aa_.a, fB ) );
	aa_.b = std::min( aa_.b, fB );
	if( aa_.b <= aa_.a + 0.05 )
	{
		//range empty or behind the file end: at least 1 s (or what is left of the file)
		aa_.b = std::min( fB, aa_.a + 1 );
		if( aa_.b <= aa_.a + 0.05 ) aa_.a = std::max( fA, aa_.b - 1 );
	}
	ImGui::Text( L( "Bereich: %s - %s  (%.1f s)" ), Tm( aa_.a ).c_str(), Tm( aa_.b ).c_str(), aa_.b - aa_.a );
	ImGui::SameLine();
	if( ImGui::SmallButton( L( "Ganze Datei" ) ) ) { aa_.a = off; aa_.b = off + flen; }
	ImGui::SameLine();
	ImGui::BeginDisabled( tl.loopB <= tl.loopA );
	if( ImGui::SmallButton( L( "Loop-Bereich" ) ) ) { aa_.a = tl.loopA; aa_.b = tl.loopB; }
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled( aa_.selB <= aa_.selA );
	if( ImGui::SmallButton( L( "Markierung" ) ) ) { aa_.a = aa_.selA; aa_.b = aa_.selB; }
	ImGui::EndDisabled();
	if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) ) ImGui::SetTooltip( "%s", L( "Shift + Ziehen in der Audiospur markiert einen Bereich." ) );
	{
		float fa = (float)aa_.a, fb = (float)aa_.b;
		ImGui::SetNextItemWidth( 120 * ui );
		if( ImGui::DragFloat( L( "Von (s)" ), &fa, 0.05f, 0, 36000, "%.2f" ) ) aa_.a = fa;
		ImGui::SameLine();
		ImGui::SetNextItemWidth( 120 * ui );
		if( ImGui::DragFloat( L( "Bis (s)" ), &fb, 0.05f, 0, 36000, "%.2f" ) ) aa_.b = fb;
	}
	//stage 1 (bands) when the file or the range changed
	if( aa_.frFile != at->file || fabs( aa_.frA - ( aa_.a - off ) ) > 1e-6 || fabs( aa_.frB - ( aa_.b - off ) ) > 1e-6 )
	{
		aa_.frFile = at->file;
		aa_.frA    = aa_.a - off;
		aa_.frB    = aa_.b - off;
		AudioAnalyzeFrames( *tlAudioData_, aa_.frA, aa_.frB, 100, aa_.fr );
	}
	ImGui::Separator();
	AudioShape& sh = aa_.sh;
	if( aa_.page == 0 )
	{
		//---- what to measure, how to shape it
		const char* meas[] = { L( "Lautstärke (Hüllkurve)" ), L( "Schläge (Transienten)" ), L( "Klangfarbe (dunkel - hell)" ) };
		int m = (int)sh.measure;
		ImGui::SetNextItemWidth( 230 * ui );
		if( ImGui::Combo( L( "Messen" ), &m, meas, 3 ) ) sh.measure = (AudioMeasure)m;
		if( sh.measure != AudioMeasure::Brightness )
		{
			const char* bands[] = { L( "Gesamt" ), L( "Bass (bis 150 Hz)" ), L( "Mitten (250 Hz - 2,5 kHz)" ), L( "Höhen (ab 5 kHz)" ) };
			ImGui::SameLine();
			ImGui::SetNextItemWidth( 190 * ui );
			ImGui::Combo( L( "Band" ), &sh.band, bands, 4 );
		}
		if( sh.measure == AudioMeasure::Hits )
		{
			ImGui::SetNextItemWidth( 160 * ui );
			ImGui::SliderFloat( L( "Empfindlichkeit" ), &sh.sens, 0, 1, "%.2f" );
			ImGui::SameLine();
			ImGui::SetNextItemWidth( 120 * ui );
			ImGui::SliderFloat( L( "Impulslänge (s)" ), &sh.hitLen, 0.02f, 1.0f, "%.2f" );
			ImGui::SetNextItemWidth( 160 * ui );
			ImGui::SliderFloat( L( "Mindestabstand (s)" ), &sh.minGap, 0.03f, 1.0f, "%.2f" );
			ImGui::SameLine();
			const char* forms[] = { L( "abklingend" ), L( "Rechteck" ) };
			ImGui::SetNextItemWidth( 120 * ui );
			ImGui::Combo( L( "Form" ), &sh.hitForm, forms, 2 );
			ImGui::Checkbox( L( "Höhe folgt der Lautstärke" ), &sh.hitStrength );
		}
		else
		{
			ImGui::SetNextItemWidth( 160 * ui );
			ImGui::SliderFloat( L( "Anstieg (ms)" ), &sh.attackMs, 0, 500, "%.0f" );
			ImGui::SameLine();
			ImGui::SetNextItemWidth( 160 * ui );
			ImGui::SliderFloat( L( "Abfall (ms)" ), &sh.releaseMs, 0, 2000, "%.0f" );
		}
		ImGui::SetNextItemWidth( 160 * ui );
		ImGui::SliderFloat( L( "Schwelle" ), &sh.gate, 0, 0.9f, "%.2f" );
		ImGui::SameLine();
		ImGui::SetNextItemWidth( 160 * ui );
		ImGui::SliderFloat( L( "Kurve" ), &sh.gamma, 0.3f, 4.0f, "%.2f" );
		if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "über 1 = mehr Kontrast (nur Spitzen), unter 1 = weicher" ) );
		if( sh.measure == AudioMeasure::Level ) { ImGui::Checkbox( L( "Logarithmisch (dB)" ), &sh.db ); ImGui::SameLine(); }
		ImGui::Checkbox( L( "Umkehren" ), &sh.invert );
	}
	//stage 2: the curve (cheap, every frame); the key estimate only when it changed
	{
		std::vector< float > c;
		aa_.hits = AudioShapeCurve( aa_.fr, sh, c );
		static float lastEps = -1;
		if( c != aa_.curve || lastEps != aa_.eps )
		{
			aa_.curve = c;
			lastEps   = aa_.eps;
			std::vector< std::pair< double, V3 > > pts( c.size() );
			for( size_t i = 0; i < c.size(); ++i ) pts[ i ] = { i * aa_.fr.step, V3( c[ i ], 0, 0 ) };
			std::vector< int > keep;
			TlThin( pts, std::max( 0.0005f, aa_.eps ), false, keep );
			aa_.keys = (int)keep.size();
		}
	}
	//---- preview: waveform + curve
	{
		const float w = std::max( 400 * ui, ImGui::GetContentRegionAvail().x ), h = ( aa_.page == 0 ? 150 : 80 ) * ui;
		const ImVec2 p0 = ImGui::GetCursorScreenPos();
		ImGui::InvisibleButton( "##aaprev", ImVec2( w, h ) );
		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->AddRectFilled( p0, ImVec2( p0.x + w, p0.y + h ), IM_COL32( 16, 18, 24, 255 ), 4 * ui );
		const double fa = aa_.a - off, fb = aa_.b - off, sp = std::max( 1e-6, fb - fa );
		const float cy = p0.y + h * 0.5f;
		for( float x = 0; x < w; x += 1 )
		{
			const float pk = tlAudioData_->PeakAt( fa + sp * x / w, fa + sp * ( x + 1 ) / w ) * at->gain;
			const float a  = std::max( 0.5f, std::min( 1.0f, pk ) * h * 0.45f );
			dl->AddLine( ImVec2( p0.x + x, cy - a ), ImVec2( p0.x + x, cy + a ), IM_COL32( 70, 80, 100, 255 ) );
		}
		const int n = (int)aa_.curve.size();
		if( n > 1 )
		{
			std::vector< ImVec2 > poly;
			poly.reserve( (size_t)w + 2 );
			const float stepX = std::max( 1.0f, w / n );
			for( float x = 0; x <= w; x += stepX )
			{
				//highest value under this pixel (no hit gets lost when zoomed out)
				const int i0 = std::min( n - 1, (int)( x / w * n ) ), i1 = std::min( n, std::max( i0 + 1, (int)( ( x + stepX ) / w * n ) ) );
				float v = 0;
				for( int i = i0; i < i1; ++i ) v = std::max( v, aa_.curve[ i ] );
				poly.push_back( ImVec2( p0.x + x, p0.y + h - 3 * ui - v * ( h - 6 * ui ) ) );
			}
			dl->AddPolyline( poly.data(), (int)poly.size(), IM_COL32( 255, 196, 70, 255 ), 0, 1.6f * ui );
		}
		if( ImGui::IsItemHovered() )
		{
			const float u = ( ImGui::GetIO().MousePos.x - p0.x ) / w;
			const int i   = Clamp( (int)( u * n ), 0, std::max( 0, n - 1 ) );
			ImGui::SetTooltip( "%s  %.0f %%", Tm( aa_.a + u * sp ).c_str(), n ? aa_.curve[ i ] * 100 : 0.0f );
		}
	}
	if( sh.measure == AudioMeasure::Hits ) ImGui::Text( L( "%d Schläge erkannt" ), aa_.hits );
	ImGui::SetNextItemWidth( 160 * ui );
	{
		// Genauigkeit 0..100 % (höher = mehr Keys) auf die Toleranz eps 0.15..0.002 (logarithmisch)
		const float eMax = 0.15f, eMin = 0.002f;
		float prec = 100.0f * std::log( std::max( eMin, std::min( eMax, aa_.eps ) ) / eMax ) / std::log( eMin / eMax );
		if( ImGui::SliderFloat( L( "Genauigkeit" ), &prec, 0.0f, 100.0f, "%.0f %%" ) )
			aa_.eps = eMax * std::pow( eMin / eMax, Clamp( prec, 0.0f, 100.0f ) / 100.0f );
	}
	if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "Wie genau die Keys der Kurve folgen: höher = mehr Keys" ) );
	ImGui::SameLine();
	ImGui::TextDisabled( L( "ergibt ca. %d Keys je Kanal" ), aa_.keys );
	ImGui::Separator();
	if( aa_.page == 0 )
	{
		if( ImGui::Button( L( "Weiter: Ziel wählen >" ) ) ) aa_.page = 1;
		ImGui::End();
		return;
	}
	//---- page 2: which parameters the analysis drives
	ImGui::TextUnformatted( L( "Welche Parameter soll die Analyse steuern?" ) );
	std::vector< const TlTrack* > tracks;
	for( auto& t : tl.tracks )
		if( t.kind == TlTrackKind::Fixtures || t.kind == TlTrackKind::Dmx ) tracks.push_back( &t );
	char selLbl[ 64 ];
	snprintf( selLbl, sizeof( selLbl ), L( "Markierte Lampen (%d)" ), (int)sel.size() );
	ImGui::RadioButton( ( std::string( selLbl ) + "###aasel" ).c_str(), &aa_.target, 0 );//stable ID while the count changes
	ImGui::SameLine();
	ImGui::BeginDisabled( tracks.empty() );
	ImGui::RadioButton( L( "Spur:" ), &aa_.target, 1 );
	ImGui::EndDisabled();
	const TlTrack* tt = nullptr;
	if( aa_.target == 1 )
	{
		for( auto* t : tracks )
			if( t->uid == aa_.track ) tt = t;
		if( !tt && !tracks.empty() ) { tt = tracks[ 0 ]; aa_.track = tt->uid; }
		ImGui::SameLine();
		ImGui::SetNextItemWidth( 220 * ui );
		if( ImGui::BeginCombo( "##aatrack", tt ? tt->name.c_str() : "" ) )
		{
			for( auto* t : tracks )
			{
				ImGui::PushID( (int)t->uid );
				if( ImGui::Selectable( t->name.c_str(), t == tt ) ) { aa_.track = t->uid; tt = t; }
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
	}
	//channel list of the target (rebuilt when it changes; choices of the same channel are kept)
	std::vector< int > ids = aa_.target == 0 ? sel : tt && tt->kind == TlTrackKind::Fixtures ? tt->fixtures : std::vector< int >();
	std::string key = std::to_string( aa_.target ) + ":" + std::to_string( tt ? tt->uid : 0 ) + ":" + std::to_string( tt ? tt->lanes.size() : 0 );
	for( int id : ids ) key += "," + std::to_string( id );
	if( key != aa_.chansKey )
	{
		aa_.chansKey = key;
		std::vector< AudioAnaChan > old = aa_.chans, nc;
		auto keepOld = [ & ]( AudioAnaChan& c ) {
			for( auto& o : old )
				if( o.kind == c.kind && o.attr == c.attr && o.lane == c.lane ) { c.on = o.on; c.lo = o.lo; c.hi = o.hi; c.cLo = o.cLo; c.cHi = o.cHi; return true; }
			return false;
		};
		if( tt && tt->kind == TlTrackKind::Dmx )
			for( int i = 0; i < (int)tt->lanes.size(); ++i )
			{
				AudioAnaChan c;
				c.kind = TlLaneKind::Dmx;
				c.attr = Attr::None;
				c.lane = i;
				c.name = TlLaneName( tt->lanes[ i ] );
				keepOld( c );
				nc.push_back( c );
			}
		else
		{
			const std::vector< Attr > attrs = TlTrackAttrs( show, ids );
			bool emit = false;
			for( Attr a : attrs ) emit = emit || IsEmitter( a );
			if( emit )
			{
				AudioAnaChan c;
				c.kind = TlLaneKind::Color;
				c.attr = Attr::None;
				c.name = L( "Farbe" );
				keepOld( c );
				nc.push_back( c );
			}
			for( Attr a : attrs )
			{
				AudioAnaChan c;
				c.attr = a;
				c.name = AttrName( a );
				if( a == Attr::Pan || a == Attr::Tilt ) { c.lo = 0.4f; c.hi = 0.6f; }
				if( !keepOld( c ) ) c.on = a == Attr::Dimmer && old.empty();
				nc.push_back( c );
			}
		}
		aa_.chans = nc;
	}
	if( aa_.chans.empty() )
		ImGui::TextDisabled( "%s", aa_.target == 0 ? L( "Erst Lampen markieren (Patch-Liste oder 3D-Ansicht)." ) : L( "Die Spur hat keine Kanäle." ) );
	else if( ImGui::BeginTable( "##aach", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2( 0, std::min( 10.0f, (float)aa_.chans.size() + 1.5f ) * ImGui::GetFrameHeightWithSpacing() ) ) )
	{
		ImGui::TableSetupColumn( L( "Kanal" ), ImGuiTableColumnFlags_WidthFixed, 170 * ui );
		ImGui::TableSetupColumn( L( "leise" ), ImGuiTableColumnFlags_WidthFixed, 110 * ui );
		ImGui::TableSetupColumn( L( "laut" ), ImGuiTableColumnFlags_WidthFixed, 110 * ui );
		ImGui::TableSetupColumn( "", ImGuiTableColumnFlags_WidthFixed, 60 * ui );
		ImGui::TableSetupScrollFreeze( 0, 1 );
		ImGui::TableHeadersRow();
		for( int i = 0; i < (int)aa_.chans.size(); ++i )
		{
			AudioAnaChan& c = aa_.chans[ i ];
			ImGui::PushID( i );
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::Checkbox( c.name.c_str(), &c.on );
			ImGui::BeginDisabled( !c.on );
			if( c.kind == TlLaneKind::Color )
			{
				ImGui::TableNextColumn();
				ImGui::ColorEdit3( "##clo", &c.cLo.x, ImGuiColorEditFlags_NoInputs );
				ImGui::TableNextColumn();
				ImGui::ColorEdit3( "##chi", &c.cHi.x, ImGuiColorEditFlags_NoInputs );
				ImGui::TableNextColumn();
				if( ImGui::SmallButton( "<>" ) ) std::swap( c.cLo, c.cHi );
			}
			else
			{
				float lo = c.lo * 100, hi = c.hi * 100;
				ImGui::TableNextColumn();
				ImGui::SetNextItemWidth( -1 );
				if( ImGui::DragFloat( "##lo", &lo, 0.5f, 0, 100, "%.0f %%" ) ) c.lo = Clamp( lo / 100, 0.0f, 1.0f );
				ImGui::TableNextColumn();
				ImGui::SetNextItemWidth( -1 );
				if( ImGui::DragFloat( "##hi", &hi, 0.5f, 0, 100, "%.0f %%" ) ) c.hi = Clamp( hi / 100, 0.0f, 1.0f );
				ImGui::TableNextColumn();
				if( ImGui::SmallButton( "<>" ) ) std::swap( c.lo, c.hi );
			}
			if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "Umkehren (leise und laut tauschen)" ) );
			ImGui::EndDisabled();
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	const char* mixes[] = { L( "Ersetzen" ), L( "Multiplizieren" ), L( "Maximum" ), L( "Addieren" ) };
	ImGui::SetNextItemWidth( 160 * ui );
	ImGui::Combo( L( "Mit vorhandenen Keys" ), &aa_.mix, mixes, 4 );
	if( ImGui::IsItemHovered() ) ImGui::SetTooltip( "%s", L( "Ersetzen: im Bereich gilt nur die Analyse, davor und danach bleibt alles.\nMultiplizieren: der bisherige Verlauf pulsiert mit der Musik.\nMaximum / Addieren: die Analyse kommt obendrauf." ) );
	const bool fixtures = aa_.target == 0 || ( tt && tt->kind == TlTrackKind::Fixtures );
	if( fixtures )
	{
		const char* dists[] = { L( "Alle Lampen gleich" ), L( "Lauflicht über die Lampen" ) };
		ImGui::SetNextItemWidth( 160 * ui );
		ImGui::Combo( L( "Verteilung" ), &aa_.dist, dists, 2 );
		if( aa_.dist == 1 )
		{
			const char* orders[] = { L( "Spur-Reihenfolge" ), L( "links -> rechts" ), L( "Mitte nach außen" ), L( "umgekehrt" ), L( "vorne -> hinten" ), L( "außen nach innen" ) };
			ImGui::SetNextItemWidth( 120 * ui );
			ImGui::SliderFloat( L( "Versatz (s)" ), &aa_.fanTime, -2, 2, "%.2f" );
			ImGui::SameLine();
			ImGui::SetNextItemWidth( 150 * ui );
			ImGui::Combo( L( "Reihenfolge" ), &aa_.fanOrder, orders, 6 );
			ImGui::TextDisabled( "%s", L( "Setzt den Fächer der Time Lane (gilt für die ganze Lane)." ) );
		}
	}
	ImGui::Separator();
	if( ImGui::Button( L( "< Zurück" ) ) ) aa_.page = 0;
	ImGui::SameLine();
	int on = 0;
	for( auto& c : aa_.chans ) on += c.on ? 1 : 0;
	ImGui::BeginDisabled( on == 0 );
	if( ImGui::Button( L( "Keys erzeugen" ) ) || ( aa_.autoApply && on > 0 ) ) { const bool close = aa_.autoApply && aa_.autoClose; aa_.autoApply = false; AudioAnalyzeApply(); if( close ) aa_.open = false; }
	ImGui::EndDisabled();
	if( !aa_.status.empty() ) { ImGui::SameLine(); ImGui::TextColored( ImVec4( 0.55f, 0.9f, 0.6f, 1 ), "%s", aa_.status.c_str() ); }
	ImGui::End();
}
}//namespace ls
