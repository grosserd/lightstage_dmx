// LightStage 2.4: audio analyzer (see audio_analyze.h)
#include "audio_analyze.h"
#include <algorithm>
#include <cmath>

namespace ls
{
namespace
{
//RBJ biquad (direct form I)
struct Biquad
{
	float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
	float x1 = 0, x2 = 0, y1 = 0, y2 = 0;
	void Set( bool high, double f, double rate )
	{
		const double w = 2 * 3.14159265358979 * std::min( f, rate * 0.45 ) / rate, c = cos( w ), al = sin( w ) / ( 2 * 0.7071 );
		const double a0 = 1 + al;
		if( high ) { b0 = (float)( ( 1 + c ) / 2 / a0 ); b1 = (float)( -( 1 + c ) / a0 ); }
		else { b0 = (float)( ( 1 - c ) / 2 / a0 ); b1 = (float)( ( 1 - c ) / a0 ); }
		b2 = b0;
		a1 = (float)( -2 * c / a0 );
		a2 = (float)( ( 1 - al ) / a0 );
	}
	float Run( float x )
	{
		const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
		x2 = x1; x1 = x; y2 = y1; y1 = y;
		return y;
	}
};
}

void AudioAnalyzeFrames( const AudioData& d, double a, double b, double fps, AudioFrames& out )
{
	for( auto& v : out.band ) v.clear();
	const double len = d.Seconds();
	a = std::max( 0.0, std::min( a, len ) );
	b = std::max( a, std::min( b, len ) );
	fps      = std::max( 10.0, std::min( fps, 500.0 ) );
	out.t0   = a;
	out.step = 1.0 / fps;
	if( b - a < out.step || d.ch <= 0 || d.rate <= 0 ) return;
	//filters: bass = 2x low pass 150 Hz, mids = high pass 250 + low pass 2500 Hz, highs = 2x high pass 5 kHz
	Biquad bass[ 2 ], mid[ 2 ], high[ 2 ];
	bass[ 0 ].Set( false, 150, d.rate ); bass[ 1 ].Set( false, 150, d.rate );
	mid[ 0 ].Set( true, 250, d.rate ); mid[ 1 ].Set( false, 2500, d.rate );
	high[ 0 ].Set( true, 5000, d.rate ); high[ 1 ].Set( true, 5000, d.rate );
	const long long frames = (long long)( d.pcm.size() / d.ch );
	const long long f0     = (long long)( a * d.rate ), f1 = std::min( frames, (long long)( b * d.rate ) );
	const long long warm   = std::max( 0LL, f0 - d.rate / 5 );//filters settle 0.2 s before the range
	const double hop       = d.rate / fps;
	const int n            = (int)floor( ( f1 - f0 ) / hop );
	for( auto& v : out.band ) v.assign( n, 0 );
	double acc[ AbCount ] = {};
	int cnt = 0, fi = 0;
	long long next = f0 + (long long)hop;
	const float sc = 1.0f / ( 32768.0f * d.ch );
	for( long long f = warm; f < f1 && fi < n; ++f )
	{
		float x = 0;
		const int16_t* p = &d.pcm[ (size_t)f * d.ch ];
		for( int c = 0; c < d.ch; ++c ) x += p[ c ];
		x *= sc;
		const float lo = bass[ 1 ].Run( bass[ 0 ].Run( x ) );
		const float mi = mid[ 1 ].Run( mid[ 0 ].Run( x ) );
		const float hi = high[ 1 ].Run( high[ 0 ].Run( x ) );
		if( f < f0 ) continue;
		acc[ AbFull ] += x * x;
		acc[ AbBass ] += lo * lo;
		acc[ AbMid ] += mi * mi;
		acc[ AbHigh ] += hi * hi;
		++cnt;
		if( f + 1 >= next )
		{
			for( int k = 0; k < AbCount; ++k ) { out.band[ k ][ fi ] = (float)sqrt( acc[ k ] / std::max( 1, cnt ) ); acc[ k ] = 0; }
			cnt = 0;
			++fi;
			next = f0 + (long long)( hop * ( fi + 1 ) );
		}
	}
}

int AudioShapeCurve( const AudioFrames& fr, const AudioShape& sh, std::vector< float >& out )
{
	const int n = (int)fr.Size();
	out.assign( n, 0 );
	if( n == 0 ) return 0;
	const double fps = 1.0 / fr.step;
	const int band   = std::max( 0, std::min( sh.band, AbCount - 1 ) );
	const auto& e    = fr.band[ band ];
	float mx         = 1e-9f;
	for( float v : e ) mx = std::max( mx, v );
	int hits = 0;
	if( sh.measure == AudioMeasure::Hits )
	{
		//onset: the fast level jumps over its slow average (and over the gate); then a pulse of hitLen
		const float ratio = 1.15f + 2.6f * ( 1 - std::max( 0.0f, std::min( 1.0f, sh.sens ) ) );
		const double ks   = exp( -1.0 / ( 0.25 * fps ) );
		double slow       = e[ 0 ];
		const int gap     = std::max( 1, (int)( sh.minGap * fps + 0.5 ) );
		const int len     = std::max( 1, (int)( sh.hitLen * fps + 0.5 ) );
		int last          = -gap;
		for( int i = 1; i < n; ++i )
		{
			const float v = e[ i ];
			if( v > slow * ratio && v >= sh.gate * mx && v > e[ i - 1 ] && i - last >= gap )
			{
				//the pulse starts at the onset; its height comes from the peak of the rise (up to 3 frames later)
				int pk = i;
				while( pk + 1 < n && pk - i < 3 && e[ pk + 1 ] > e[ pk ] ) ++pk;
				const float h = sh.hitStrength ? std::min( 1.0f, e[ pk ] / mx ) : 1.0f;
				for( int j = 0; j < len && i + j < n; ++j )
				{
					const float p = sh.hitForm == 1 ? h : h * ( 1.0f - (float)j / len );
					out[ i + j ]  = std::max( out[ i + j ], p );
				}
				last = i;
				++hits;
			}
			slow = slow * ks + v * ( 1 - ks );
		}
	}
	else
	{
		std::vector< float > raw( n );
		if( sh.measure == AudioMeasure::Brightness )
		{
			//share of the highs (+ half the mids) in the whole sound, stretched over the range
			float lo = 1e9f, hi = -1e9f;
			for( int i = 0; i < n; ++i )
			{
				const float f = fr.band[ AbFull ][ i ];
				raw[ i ]      = f > mx * 0.02f ? ( fr.band[ AbHigh ][ i ] + 0.5f * fr.band[ AbMid ][ i ] ) / f : -1;
				if( raw[ i ] >= 0 ) { lo = std::min( lo, raw[ i ] ); hi = std::max( hi, raw[ i ] ); }
			}
			for( auto& v : raw ) v = v < 0 || hi <= lo ? 0 : ( v - lo ) / ( hi - lo );
		}
		else
			for( int i = 0; i < n; ++i ) raw[ i ] = e[ i ] / mx;
		if( sh.db && sh.measure == AudioMeasure::Level )
			for( auto& v : raw ) v = std::max( 0.0f, 1.0f + 20.0f * log10f( std::max( v, 1e-6f ) ) / 36.0f );
		//envelope: attack / release
		const float ka = sh.attackMs > 0.5f ? (float)exp( -1.0 / ( sh.attackMs * 0.001 * fps ) ) : 0;
		const float kr = sh.releaseMs > 0.5f ? (float)exp( -1.0 / ( sh.releaseMs * 0.001 * fps ) ) : 0;
		float env      = raw[ 0 ];
		for( int i = 0; i < n; ++i )
		{
			const float k = raw[ i ] > env ? ka : kr;
			env           = env * k + raw[ i ] * ( 1 - k );
			out[ i ]      = env;
		}
		//gate
		const float g = std::max( 0.0f, std::min( 0.95f, sh.gate ) );
		for( auto& v : out ) v = v <= g ? 0 : ( v - g ) / ( 1 - g );
	}
	const float gm = std::max( 0.1f, sh.gamma );
	for( auto& v : out )
	{
		v = std::max( 0.0f, std::min( 1.0f, v ) );
		if( gm != 1.0f ) v = powf( v, gm );
		if( sh.invert ) v = 1 - v;
	}
	return hits;
}
}//namespace ls
