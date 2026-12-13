// LightStage 2.0: audio file + playback, LTC decoder / encoder / input
#include "audio.h"
#include "common.h"
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#else
#include "platform/win32_compat.h"
#include "miniaudio.h"
#endif
#include <algorithm>
#include <cmath>

namespace ls
{
#ifdef _WIN32
template< class T > static void Rel( T*& p )
{
	if( p ) p->Release();
	p = nullptr;
}
#endif

//================================================================ file
float AudioData::PeakAt( double a, double b ) const
{
	if( peaks.empty() || rate <= 0 ) return 0;
	long long i0 = (long long)floor( a * rate / peakStep ), i1 = (long long)ceil( b * rate / peakStep );
	i0 = std::max( 0LL, i0 );
	i1 = std::min( (long long)peaks.size(), std::max( i0 + 1, i1 ) );
	int m = 0;
	for( long long i = i0; i < i1; ++i ) m = std::max( m, (int)peaks[ i ] );
	return m / 255.0f;
}
bool LoadAudioFile( const std::string& file, AudioData& out, std::string& err )
{
#ifdef _WIN32
	static std::once_flag once;
	std::call_once( once, [] { MFStartup( MF_VERSION, MFSTARTUP_FULL ); } );
	const HRESULT co = CoInitializeEx( nullptr, COINIT_MULTITHREADED );
	IMFSourceReader* rd = nullptr;
	IMFMediaType* mt    = nullptr;
	bool ok             = false;
	out                 = AudioData();
	out.file            = file;
	do
	{
		if( FAILED( MFCreateSourceReaderFromURL( Widen( file ).c_str(), nullptr, &rd ) ) ) { err = "cannot open the file"; break; }
		rd->SetStreamSelection( (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE );
		if( FAILED( rd->SetStreamSelection( (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE ) ) ) { err = "no audio stream"; break; }
		if( FAILED( MFCreateMediaType( &mt ) ) ) break;
		mt->SetGUID( MF_MT_MAJOR_TYPE, MFMediaType_Audio );
		mt->SetGUID( MF_MT_SUBTYPE, MFAudioFormat_PCM );
		mt->SetUINT32( MF_MT_AUDIO_BITS_PER_SAMPLE, 16 );
		if( FAILED( rd->SetCurrentMediaType( (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, mt ) ) ) { err = "cannot decode to PCM"; break; }
		Rel( mt );
		if( FAILED( rd->GetCurrentMediaType( (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &mt ) ) ) break;
		UINT32 rate = 0, ch = 0;
		mt->GetUINT32( MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate );
		mt->GetUINT32( MF_MT_AUDIO_NUM_CHANNELS, &ch );
		if( !rate || !ch ) { err = "unknown format"; break; }
		out.rate = (int)rate;
		out.ch   = (int)ch;
		for( ;; )
		{
			DWORD flags   = 0;
			IMFSample* sm = nullptr;
			if( FAILED( rd->ReadSample( (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &sm ) ) ) break;
			if( sm )
			{
				IMFMediaBuffer* b = nullptr;
				if( SUCCEEDED( sm->ConvertToContiguousBuffer( &b ) ) )
				{
					BYTE* p  = nullptr;
					DWORD n  = 0;
					if( SUCCEEDED( b->Lock( &p, nullptr, &n ) ) )
					{
						const int16_t* s = (const int16_t*)p;
						out.pcm.insert( out.pcm.end(), s, s + n / 2 );
						b->Unlock();
					}
					b->Release();
				}
				sm->Release();
			}
			if( flags & MF_SOURCE_READERF_ENDOFSTREAM ) break;
			if( out.pcm.size() > (size_t)rate * ch * 60 * 120 ) break;//2 hours
		}
		ok = !out.pcm.empty();
		if( !ok ) err = "no audio data";
	} while( false );
	Rel( mt );
	Rel( rd );
	if( SUCCEEDED( co ) ) CoUninitialize();
#else
	//Linux: miniaudio (wav, mp3, flac), else ffmpeg if installed (aiff, m4a, aac, wma ...)
	bool ok      = false;
	out          = AudioData();
	out.file     = file;
	const std::string path = LsPath( file.c_str() );
	{
		ma_decoder_config cfg = ma_decoder_config_init( ma_format_s16, 0, 0 );
		ma_decoder dec;
		if( ma_decoder_init_file( path.c_str(), &cfg, &dec ) == MA_SUCCESS )
		{
			out.rate = (int)dec.outputSampleRate;
			out.ch   = (int)dec.outputChannels;
			std::vector< int16_t > buf( (size_t)4096 * std::max( 1, out.ch ) );
			for( ;; )
			{
				ma_uint64 got = 0;
				if( ma_decoder_read_pcm_frames( &dec, buf.data(), 4096, &got ) != MA_SUCCESS && got == 0 ) break;
				if( got == 0 ) break;
				out.pcm.insert( out.pcm.end(), buf.begin(), buf.begin() + (size_t)got * out.ch );
				if( out.pcm.size() > (size_t)out.rate * out.ch * 60 * 120 ) break;//2 hours
			}
			ma_decoder_uninit( &dec );
			ok = !out.pcm.empty() && out.rate > 0 && out.ch > 0;
		}
	}
	if( !ok )
	{
		const std::string ff = LsFindProgram( "ffmpeg" );
		if( ff.empty() ) err = "format not supported (install ffmpeg for aiff / m4a / wma)";
		else
		{
			std::string q = "'";
			for( char c : path ) q += c == '\'' ? std::string( "'\\''" ) : std::string( 1, c );
			q += "'";
			out.rate = 48000;
			out.ch   = 2;
			out.pcm.clear();
			if( FILE* p = popen( ( "ffmpeg -v error -nostdin -i " + q + " -vn -f s16le -acodec pcm_s16le -ac 2 -ar 48000 - 2>/dev/null" ).c_str(), "r" ) )
			{
				std::vector< int16_t > buf( 8192 );
				size_t n;
				while( ( n = fread( buf.data(), 2, buf.size(), p ) ) > 0 )
				{
					out.pcm.insert( out.pcm.end(), buf.begin(), buf.begin() + n );
					if( out.pcm.size() > (size_t)48000 * 2 * 60 * 120 ) break;
				}
				pclose( p );
			}
			out.pcm.resize( out.pcm.size() / 2 * 2 );
			ok = !out.pcm.empty();
			if( !ok ) err = "cannot open the file";
		}
	}
#endif
	if( !ok ) return false;
	const size_t frames = out.pcm.size() / out.ch;
	out.peaks.resize( ( frames + out.peakStep - 1 ) / out.peakStep );
	for( size_t i = 0; i < out.peaks.size(); ++i )
	{
		int m           = 0;
		const size_t a  = i * out.peakStep * out.ch, b = std::min( out.pcm.size(), ( i + 1 ) * out.peakStep * out.ch );
		for( size_t k = a; k < b; ++k ) m = std::max( m, abs( (int)out.pcm[ k ] ) );
		out.peaks[ i ] = (uint8_t)std::min( 255, m * 255 / 32767 );
	}
	return true;
}

//================================================================ playback
void AudioPlayer::SetData( std::shared_ptr< const AudioData > d )
{
	Stop();
	data_ = std::move( d );
}
void AudioPlayer::Play( double sec )
{
	Stop();
	if( !data_ || data_->pcm.empty() ) return;
	run_      = true;
	startSec_ = sec;
	played_   = 0;
	rate_     = data_->rate;
	th_       = std::thread( [ this, sec ] { Loop( sec ); } );
}
#ifdef _WIN32
void AudioPlayer::Stop()
{
	run_ = false;
	if( HWAVEOUT w = (HWAVEOUT)dev_.load() ) waveOutReset( w );
	if( th_.joinable() ) th_.join();
}
double AudioPlayer::Position() const
{
	if( !run_ ) return startSec_;
	double frames = (double)played_;
	if( HWAVEOUT w = (HWAVEOUT)dev_.load() )
	{
		MMTIME t{};
		t.wType = TIME_SAMPLES;
		if( waveOutGetPosition( w, &t, sizeof( t ) ) == MMSYSERR_NOERROR && t.wType == TIME_SAMPLES ) frames = t.u.sample;
	}
	return startSec_ + frames / std::max( 1, rate_ );
}
void AudioPlayer::Loop( double sec )
{
	std::shared_ptr< const AudioData > d = data_;
	const int ch = std::min( 2, d->ch ), rate = d->rate;
	WAVEFORMATEX wf{};
	wf.wFormatTag      = WAVE_FORMAT_PCM;
	wf.nChannels       = (WORD)ch;
	wf.nSamplesPerSec  = rate;
	wf.wBitsPerSample  = 16;
	wf.nBlockAlign     = (WORD)( ch * 2 );
	wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
	HANDLE ev          = CreateEventW( nullptr, FALSE, FALSE, nullptr );
	HWAVEOUT w         = nullptr;
	if( waveOutOpen( &w, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT ) != MMSYSERR_NOERROR )
	{
		error = "no audio output";
		CloseHandle( ev );
		run_ = false;
		return;
	}
	dev_ = w;
	const int kBufs = 4, kFrames = 2048;
	std::vector< int16_t > mem( (size_t)kBufs * kFrames * ch );
	WAVEHDR hdr[ kBufs ]{};
	long long cur = (long long)llround( sec * rate );//frame in the file (negative = silence)
	auto fill     = [ & ]( int i ) {
		int16_t* o    = mem.data() + (size_t)i * kFrames * ch;
		const float g = gain_;
		for( int k = 0; k < kFrames; ++k, ++cur )
			for( int c = 0; c < ch; ++c )
			{
				int v = 0;
				if( cur >= 0 && (size_t)cur * d->ch + c < d->pcm.size() ) v = (int)lroundf( d->pcm[ (size_t)cur * d->ch + std::min( c, d->ch - 1 ) ] * g );
				o[ k * ch + c ] = (int16_t)Clamp( v, -32768, 32767 );
			}
		hdr[ i ].lpData         = (LPSTR)o;
		hdr[ i ].dwBufferLength = kFrames * ch * 2;
		hdr[ i ].dwFlags        = 0;
		waveOutPrepareHeader( w, &hdr[ i ], sizeof( WAVEHDR ) );
		waveOutWrite( w, &hdr[ i ], sizeof( WAVEHDR ) );
	};
	for( int i = 0; i < kBufs; ++i ) fill( i );
	while( run_ )
	{
		WaitForSingleObject( ev, 50 );
		for( int i = 0; i < kBufs && run_; ++i )
			if( hdr[ i ].dwFlags & WHDR_DONE )
			{
				waveOutUnprepareHeader( w, &hdr[ i ], sizeof( WAVEHDR ) );
				played_ += kFrames;
				if( cur > (long long)( d->pcm.size() / d->ch ) + rate ) continue;//past the end: let it run out
				fill( i );
			}
	}
	waveOutReset( w );
	for( int i = 0; i < kBufs; ++i )
		if( hdr[ i ].dwFlags & WHDR_PREPARED ) waveOutUnprepareHeader( w, &hdr[ i ], sizeof( WAVEHDR ) );
	dev_ = nullptr;
	waveOutClose( w );
	CloseHandle( ev );
}

#else
void AudioPlayer::Stop()
{
	run_ = false;
	if( th_.joinable() ) th_.join();
}
double AudioPlayer::Position() const
{
	if( !run_ ) return startSec_;
	return startSec_ + (double)played_ / std::max( 1, rate_ );
}
namespace
{
struct PlayState
{
	std::shared_ptr< const AudioData > d;
	int ch          = 2;
	long long cur   = 0;
	std::atomic< float >* gain = nullptr;
	std::atomic< long long >* played = nullptr;
};
}//namespace
static void PlayCb( ma_device* dev, void* outp, const void*, ma_uint32 frames )
{
	PlayState* st     = (PlayState*)dev->pUserData;
	int16_t* o        = (int16_t*)outp;
	const AudioData& d = *st->d;
	const float g     = *st->gain;
	for( ma_uint32 k = 0; k < frames; ++k, ++st->cur )
		for( int c = 0; c < st->ch; ++c )
		{
			int v = 0;
			if( st->cur >= 0 && (size_t)st->cur * d.ch + c < d.pcm.size() ) v = (int)lroundf( d.pcm[ (size_t)st->cur * d.ch + std::min( c, d.ch - 1 ) ] * g );
			o[ k * st->ch + c ] = (int16_t)Clamp( v, -32768, 32767 );
		}
	*st->played += frames;
}
void AudioPlayer::Loop( double sec )
{
	PlayState st;
	st.d      = data_;
	st.ch     = std::min( 2, st.d->ch );
	st.cur    = (long long)llround( sec * st.d->rate );//frame in the file (negative = silence)
	st.gain   = &gain_;
	st.played = &played_;
	ma_device_config cfg  = ma_device_config_init( ma_device_type_playback );
	cfg.playback.format   = ma_format_s16;
	cfg.playback.channels = (ma_uint32)st.ch;
	cfg.sampleRate        = (ma_uint32)st.d->rate;
	cfg.dataCallback      = PlayCb;
	cfg.pUserData         = &st;
	cfg.periodSizeInMilliseconds = 10;
	ma_device dev;
	if( ma_device_init( nullptr, &cfg, &dev ) != MA_SUCCESS || ma_device_start( &dev ) != MA_SUCCESS )
	{
		error = "no audio output";
		run_  = false;
		return;
	}
	dev_ = &dev;
	while( run_ ) Sleep( 10 );
	ma_device_uninit( &dev );
	dev_ = nullptr;
}

#endif

//================================================================ LTC
void LtcDecoder::Reset( int r )
{
	rate   = r;
	per_   = r / 2000.0f;//25 fps * 80 bits
	peak_  = 0.05f;
	count_ = 0;
	sign_  = 0;
	half_  = false;
	w0_    = 0;
	w1_    = 0;
	maxF_  = 0;
}
void LtcDecoder::Bit( int b )
{
	w0_ = ( w0_ << 1 ) | ( w1_ >> 15 );
	w1_ = (uint16_t)( ( w1_ << 1 ) | b );
}
static int LtcField( uint64_t w0, int bit, int n )
{
	int v = 0;
	for( int i = 0; i < n; ++i ) v |= (int)( ( w0 >> ( 63 - ( bit + i ) ) ) & 1 ) << i;
	return v;
}
int LtcDecoder::Feed( const float* x, int n )
{
	int got = 0;
	for( int i = 0; i < n; ++i )
	{
		const float v = x[ i ];
		peak_         = std::max( peak_ * 0.9995f, fabsf( v ) );
		const float th = peak_ * 0.25f;
		++count_;
		int sg = sign_;
		if( v > th ) sg = 1;
		else if( v < -th ) sg = -1;
		if( sg == sign_ || sg == 0 ) continue;
		const bool first = sign_ == 0;
		sign_            = sg;
		const int iv     = count_;
		count_           = 0;
		if( first ) continue;
		if( iv > per_ * 3.0f || iv < per_ * 0.2f )
		{
			//silence / noise: resynchronise
			half_ = false;
			if( iv > per_ * 3.0f && iv < rate / 400 ) per_ = iv * 0.5f;//slower code than assumed
			continue;
		}
		if( iv > per_ * 0.75f )
		{
			half_ = false;
			Bit( 0 );
			per_ = per_ * 0.9f + iv * 0.1f;
		}
		else if( !half_ )
		{
			half_ = true;
			continue;
		}
		else
		{
			half_ = false;
			Bit( 1 );
			per_ = per_ * 0.9f + iv * 2 * 0.1f;
		}
		if( w1_ == 0x3FFD )//sync word: a frame is complete
		{
			const int fu = LtcField( w0_, 0, 4 ), ft = LtcField( w0_, 8, 2 );
			const int su = LtcField( w0_, 16, 4 ), st = LtcField( w0_, 24, 3 );
			const int mu = LtcField( w0_, 32, 4 ), mt = LtcField( w0_, 40, 3 );
			const int hu = LtcField( w0_, 48, 4 ), ht = LtcField( w0_, 56, 2 );
			const int ff = ft * 10 + fu, ss = st * 10 + su, mm = mt * 10 + mu, hh = ht * 10 + hu;
			if( ff < 30 && ss < 60 && mm < 60 && hh < 24 )
			{
				f    = ff;
				s    = ss;
				m    = mm;
				h    = hh;
				drop = LtcField( w0_, 10, 1 ) != 0;
				maxF_ = std::max( maxF_, ff );
				//frame rate: from the bit length, at least what the frame numbers need
				const float est = rate / ( per_ * 80.0f );
				int fr          = est < 24.5f ? 24 : est < 27.5f ? 25 : 30;
				if( maxF_ >= fr ) fr = maxF_ >= 25 ? 30 : 25;
				fps = fr;
				++frames;
				++got;
			}
		}
	}
	return got;
}
double LtcDecoder::Seconds() const { return h * 3600.0 + m * 60.0 + s + ( f + 1.0 ) / std::max( 1, fps ); }

void LtcEncode( int h, int m, int s, int f, int fps, int rate, int frames, float amp, std::vector< float >& out )
{
	out.clear();
	float level   = amp;
	double pos    = 0;
	const double spb = (double)rate / ( fps * 80.0 );
	for( int k = 0; k < frames; ++k )
	{
		int bits[ 80 ] = {};
		auto put       = [ & ]( int at, int n, int v ) {
			for( int i = 0; i < n; ++i ) bits[ at + i ] = ( v >> i ) & 1;
		};
		put( 0, 4, f % 10 );
		put( 8, 2, f / 10 );
		put( 16, 4, s % 10 );
		put( 24, 3, s / 10 );
		put( 32, 4, m % 10 );
		put( 40, 3, m / 10 );
		put( 48, 4, h % 10 );
		put( 56, 2, h / 10 );
		const int sync[ 16 ] = { 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1 };
		for( int i = 0; i < 16; ++i ) bits[ 64 + i ] = sync[ i ];
		for( int b = 0; b < 80; ++b )
		{
			level = -level;//every bit starts with a transition
			const double end = pos + spb, mid = pos + spb * 0.5;
			while( (double)out.size() < end )
			{
				if( bits[ b ] && (double)out.size() >= mid && (double)out.size() - 1 < mid ) level = -level;
				out.push_back( level );
			}
			pos = end;
		}
		if( ++f >= fps )
		{
			f = 0;
			if( ++s >= 60 )
			{
				s = 0;
				if( ++m >= 60 ) { m = 0; h = ( h + 1 ) % 24; }
			}
		}
	}
}

#ifdef _WIN32
std::vector< std::string > LtcInput::Devices()
{
	std::vector< std::string > v;
	const UINT n = waveInGetNumDevs();
	for( UINT i = 0; i < n; ++i )
	{
		WAVEINCAPSW c{};
		if( waveInGetDevCapsW( i, &c, sizeof( c ) ) == MMSYSERR_NOERROR ) v.push_back( Narrow( c.szPname ) );
	}
	return v;
}
#else
std::vector< std::string > LtcInput::Devices()
{
	std::vector< std::string > v;
	ma_context ctx;
	if( ma_context_init( nullptr, 0, nullptr, &ctx ) != MA_SUCCESS ) return v;
	ma_device_info* cap = nullptr;
	ma_uint32 n         = 0;
	if( ma_context_get_devices( &ctx, nullptr, nullptr, &cap, &n ) == MA_SUCCESS )
		for( ma_uint32 i = 0; i < n; ++i ) v.push_back( cap[ i ].name );
	ma_context_uninit( &ctx );
	return v;
}
#endif
bool LtcInput::Start( const std::string& device, int channel )
{
	Stop();
	error.clear();
	int idx = -1;//WAVE_MAPPER
	if( !device.empty() )
	{
		const auto d = Devices();
		for( int i = 0; i < (int)d.size(); ++i )
			if( d[ i ] == device ) idx = i;
		if( idx < 0 )
		{
			error = "input not found: " + device;
			return false;
		}
	}
	dev_  = device;
	chan_ = channel;
	{
		std::lock_guard< std::mutex > l( mx_ );
		sec_ = -1;
	}
	run_ = true;
	th_  = std::thread( [ this, idx ] { Loop( idx ); } );
	return true;
}
void LtcInput::Stop()
{
	run_ = false;
	if( th_.joinable() ) th_.join();
}
bool LtcInput::Get( double& sec, int& fps, double& at ) const
{
	std::lock_guard< std::mutex > l( mx_ );
	if( sec_ < 0 ) return false;
	sec = sec_;
	fps = fps_;
	at  = at_;
	return true;
}
#ifdef _WIN32
void LtcInput::Loop( int devIdx )
{
	const int rate = 48000, ch = 2;
	WAVEFORMATEX wf{};
	wf.wFormatTag      = WAVE_FORMAT_PCM;
	wf.nChannels       = ch;
	wf.nSamplesPerSec  = rate;
	wf.wBitsPerSample  = 16;
	wf.nBlockAlign     = ch * 2;
	wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
	HANDLE ev          = CreateEventW( nullptr, FALSE, FALSE, nullptr );
	HWAVEIN w          = nullptr;
	if( waveInOpen( &w, devIdx < 0 ? WAVE_MAPPER : (UINT)devIdx, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT ) != MMSYSERR_NOERROR )
	{
		error = "cannot open the audio input";
		CloseHandle( ev );
		run_ = false;
		return;
	}
	const int kBufs = 6, kFrames = 480;//10 ms blocks
	std::vector< int16_t > mem( (size_t)kBufs * kFrames * ch );
	WAVEHDR hdr[ kBufs ]{};
	for( int i = 0; i < kBufs; ++i )
	{
		hdr[ i ].lpData         = (LPSTR)( mem.data() + (size_t)i * kFrames * ch );
		hdr[ i ].dwBufferLength = kFrames * ch * 2;
		waveInPrepareHeader( w, &hdr[ i ], sizeof( WAVEHDR ) );
		waveInAddBuffer( w, &hdr[ i ], sizeof( WAVEHDR ) );
	}
	waveInStart( w );
	LtcDecoder dec;
	dec.Reset( rate );
	std::vector< float > x( kFrames );
	while( run_ )
	{
		WaitForSingleObject( ev, 50 );
		for( int i = 0; i < kBufs && run_; ++i )
		{
			if( !( hdr[ i ].dwFlags & WHDR_DONE ) ) continue;
			const int16_t* s = (const int16_t*)hdr[ i ].lpData;
			const int n      = (int)hdr[ i ].dwBytesRecorded / ( ch * 2 );
			float pk         = 0;
			for( int k = 0; k < n; ++k )
			{
				x[ k ] = s[ k * ch + Clamp( chan_, 0, ch - 1 ) ] / 32768.0f;
				pk     = std::max( pk, fabsf( x[ k ] ) );
			}
			level_ = std::max( pk, level_ * 0.8f );
			if( dec.Feed( x.data(), n ) > 0 )
			{
				std::lock_guard< std::mutex > l( mx_ );
				sec_ = dec.Seconds();
				fps_ = dec.fps;
				at_  = Now();
			}
			waveInAddBuffer( w, &hdr[ i ], sizeof( WAVEHDR ) );
		}
	}
	waveInReset( w );
	for( int i = 0; i < kBufs; ++i ) waveInUnprepareHeader( w, &hdr[ i ], sizeof( WAVEHDR ) );
	waveInClose( w );
	CloseHandle( ev );
}
#else
namespace
{
struct LtcState
{
	LtcInput* self = nullptr;
	LtcDecoder dec;
	std::vector< float > x;
	int chan = 0;
	std::atomic< float >* level = nullptr;
	std::mutex* mx = nullptr;
	double *sec = nullptr, *at = nullptr;
	int* fps = nullptr;
};
}//namespace
static void LtcCb( ma_device* dev, void*, const void* inp, ma_uint32 frames )
{
	LtcState* st   = (LtcState*)dev->pUserData;
	const float* s = (const float*)inp;
	const int ch   = (int)dev->capture.channels;
	if( st->x.size() < frames ) st->x.resize( frames );
	float pk = 0;
	for( ma_uint32 k = 0; k < frames; ++k )
	{
		st->x[ k ] = s[ k * ch + Clamp( st->chan, 0, ch - 1 ) ];
		pk         = std::max( pk, fabsf( st->x[ k ] ) );
	}
	*st->level = std::max( pk, *st->level * 0.8f );
	if( st->dec.Feed( st->x.data(), (int)frames ) > 0 )
	{
		std::lock_guard< std::mutex > l( *st->mx );
		*st->sec = st->dec.Seconds();
		*st->fps = st->dec.fps;
		*st->at  = Now();
	}
}
void LtcInput::Loop( int devIdx )
{
	const int rate = 48000;
	ma_context ctx;
	if( ma_context_init( nullptr, 0, nullptr, &ctx ) != MA_SUCCESS ) { error = "cannot open the audio input"; run_ = false; return; }
	ma_device_info* cap = nullptr;
	ma_uint32 n         = 0;
	ma_context_get_devices( &ctx, nullptr, nullptr, &cap, &n );
	LtcState st;
	st.self  = this;
	st.chan  = chan_;
	st.level = &level_;
	st.mx    = &mx_;
	st.sec   = &sec_;
	st.at    = &at_;
	st.fps   = &fps_;
	st.dec.Reset( rate );
	ma_device_config cfg = ma_device_config_init( ma_device_type_capture );
	cfg.capture.format   = ma_format_f32;
	cfg.capture.channels = 2;
	cfg.capture.pDeviceID = devIdx >= 0 && (ma_uint32)devIdx < n ? &cap[ devIdx ].id : nullptr;
	cfg.sampleRate       = rate;
	cfg.dataCallback     = LtcCb;
	cfg.pUserData        = &st;
	cfg.periodSizeInMilliseconds = 10;
	ma_device dev;
	if( ma_device_init( &ctx, &cfg, &dev ) != MA_SUCCESS || ma_device_start( &dev ) != MA_SUCCESS )
	{
		error = "cannot open the audio input";
		ma_context_uninit( &ctx );
		run_ = false;
		return;
	}
	while( run_ ) Sleep( 20 );
	ma_device_uninit( &dev );
	ma_context_uninit( &ctx );
}
#endif
}//namespace ls
