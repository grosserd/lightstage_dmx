// patch plan import: Windows text recognition (Windows.Media.Ocr, offline, part of Windows 10 / 11).
// Compiled on Windows only, as C++20 (C++/WinRT). Runs on its own thread in the multi-threaded apartment
// (the UI thread is a single-threaded apartment because of drag & drop).
#include "patchscan.h"
#include "common.h"
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>

namespace ls
{
using namespace winrt;
using namespace winrt::Windows::Graphics::Imaging;
using namespace winrt::Windows::Media::Ocr;

namespace
{
template< class F > void OnMta( F&& f )
{
	std::thread t( [ & ]() {
		try { init_apartment( apartment_type::multi_threaded ); }
		catch( ... ) {}
		f();
		uninit_apartment();
	} );
	t.join();
}
OcrEngine Engine()
{
	OcrEngine e = OcrEngine::TryCreateFromUserProfileLanguages();
	if( !e )
		for( const wchar_t* l : { L"de-DE", L"en-US", L"en-GB" } )
		{
			winrt::Windows::Globalization::Language lang( l );
			if( OcrEngine::IsLanguageSupported( lang ) && ( e = OcrEngine::TryCreateFromLanguage( lang ) ) ) break;
		}
	return e;
}
//scaled copy (bilinear) as BGRA
std::vector< uint8_t > ScaledBgra( const ScanImage& im, int nw, int nh, bool invert )
{
	std::vector< uint8_t > o( (size_t)nw * nh * 4 );
	for( int y = 0; y < nh; ++y )
	{
		const float sy = ( y + 0.5f ) * im.h / nh - 0.5f;
		const int y0 = Clamp( (int)floorf( sy ), 0, im.h - 1 ), y1 = std::min( y0 + 1, im.h - 1 );
		const float fy = Saturate( sy - y0 );
		for( int x = 0; x < nw; ++x )
		{
			const float sx = ( x + 0.5f ) * im.w / nw - 0.5f;
			const int x0 = Clamp( (int)floorf( sx ), 0, im.w - 1 ), x1 = std::min( x0 + 1, im.w - 1 );
			const float fx = Saturate( sx - x0 );
			for( int c = 0; c < 3; ++c )
			{
				auto p = [ & ]( int xx, int yy ) { return (float)im.rgba[ ( (size_t)yy * im.w + xx ) * 4 + c ]; };
				float v = Lerp( Lerp( p( x0, y0 ), p( x1, y0 ), fx ), Lerp( p( x0, y1 ), p( x1, y1 ), fx ), fy );
				if( invert ) v = 255 - v;
				o[ ( (size_t)y * nw + x ) * 4 + ( 2 - c ) ] = (uint8_t)Clamp( v + 0.5f, 0.0f, 255.0f );
			}
			o[ ( (size_t)y * nw + x ) * 4 + 3 ] = 255;
		}
	}
	return o;
}
}//namespace

bool ScanOcrAvailable()
{
	bool ok = false;
	OnMta( [ & ]() {
		try { ok = OcrEngine::AvailableRecognizerLanguages().Size() > 0; }
		catch( ... ) { ok = false; }
	} );
	return ok;
}

bool ScanOcrImage( const ScanImage& im, std::vector< ScanWord >& words, std::string* err )
{
	words.clear();
	if( im.rgba.empty() || im.w <= 0 || im.h <= 0 ) { if( err ) *err = L( "Bild nicht geladen" ); return false; }
	bool ok = false;
	std::string e;
	OnMta( [ & ]() {
		try
		{
			OcrEngine eng = Engine();
			if( !eng ) { e = L( "Für die Windows-Texterkennung ist keine Sprache installiert (Einstellungen > Zeit und Sprache)" ); return; }
			//two passes: as it is, and larger + inverted grey. Short isolated words ("17", "HTP") are sometimes
			//missed in one pass; words of the second pass that overlap nothing of the first are added
			const int maxDim = (int)OcrEngine::MaxImageDimension();
			int lineBase     = 0;//line numbers stay unique over both passes
			auto pass        = [ & ]( float s, bool inv, std::vector< ScanWord >& out ) {
				if( std::max( im.w, im.h ) * s > maxDim ) s = (float)maxDim / std::max( im.w, im.h );
				const int nw = std::max( 1, (int)( im.w * s ) ), nh = std::max( 1, (int)( im.h * s ) );
				std::vector< uint8_t > px = ScaledBgra( im, nw, nh, inv );
				if( inv )
					for( size_t i = 0; i < px.size(); i += 4 )
					{
						const uint8_t g = (uint8_t)( ( px[ i ] * 29 + px[ i + 1 ] * 150 + px[ i + 2 ] * 77 ) >> 8 );
						px[ i ] = px[ i + 1 ] = px[ i + 2 ] = g;
					}
				winrt::Windows::Storage::Streams::Buffer buf( (uint32_t)px.size() );
				memcpy( buf.data(), px.data(), px.size() );
				buf.Length( (uint32_t)px.size() );
				SoftwareBitmap bmp( BitmapPixelFormat::Bgra8, nw, nh, BitmapAlphaMode::Premultiplied );
				bmp.CopyFromBuffer( buf );
				OcrResult r = eng.RecognizeAsync( bmp ).get();
				int li = lineBase;
				for( const OcrLine& l : r.Lines() )
				{
					++li;
					for( const OcrWord& w : l.Words() )
					{
						auto b = w.BoundingRect();
						ScanWord sw;
						sw.text  = to_string( w.Text() );
						sw.x0   = b.X / s;
						sw.y0   = b.Y / s;
						sw.x1   = ( b.X + b.Width ) / s;
						sw.y1   = ( b.Y + b.Height ) / s;
						sw.line = li;
						out.push_back( sw );
					}
				}
				lineBase = li + 1;
			};
			const float s1 = std::max( im.w, im.h ) < 1800 ? 2.0f : 1.0f;
			pass( s1, false, words );
			std::vector< ScanWord > more;
			pass( s1 * 1.5f, true, more );
			for( auto& m : more )
			{
				bool hit = false;
				for( auto& w : words )
				{
					const float ix = std::min( m.x1, w.x1 ) - std::max( m.x0, w.x0 ), iy = std::min( m.y1, w.y1 ) - std::max( m.y0, w.y0 );
					if( ix > 0 && iy > 0 ) { hit = true; break; }
				}
				if( !hit ) words.push_back( m );
			}
			ok = true;
		}
		catch( const hresult_error& x ) { e = to_string( x.message() ); }
		catch( ... ) { e = L( "Windows-Texterkennung fehlgeschlagen" ); }
	} );
	if( !ok && err ) *err = e;
	return ok;
}
}//namespace ls
