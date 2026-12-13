// LightStage 2.4: audio analyzer for the show timeline - turns a range of the audio file into a curve (0..1) that is
// written as keys into time lanes (level / bass / mids / highs, hits, brightness of the sound).
#pragma once
#include "audio.h"
#include <vector>

namespace ls
{
//stage 1: RMS per frame of the range in four bands (computed once per file / range, the shaping is cheap)
enum AudioBand { AbFull = 0, AbBass, AbMid, AbHigh, AbCount };
struct AudioFrames
{
	double t0   = 0;   //file seconds of the first frame
	double step = 0.01;//seconds per frame
	std::vector< float > band[ AbCount ];
	size_t Size() const { return band[ 0 ].size(); }
};
//a, b = file seconds (clamped to the file); fps = frames per second of the analysis
void AudioAnalyzeFrames( const AudioData& d, double a, double b, double fps, AudioFrames& out );

//stage 2: shaping into a curve 0..1
enum class AudioMeasure : uint8_t { Level, Hits, Brightness };
struct AudioShape
{
	AudioMeasure measure = AudioMeasure::Level;
	int band        = AbFull;
	float attackMs  = 10;   //envelope rises this fast
	float releaseMs = 180;  //and falls this slowly
	float gate      = 0.05f;//below = 0, above stretched to 0..1
	float gamma     = 1.0f; //curve (> 1 = more contrast)
	bool db         = false;//logarithmic (36 dB range under the loudest frame)
	bool invert     = false;
	//hits
	float sens      = 0.5f; //0..1 sensitivity
	float hitLen    = 0.15f;//seconds a hit lasts
	float minGap    = 0.08f;//seconds between two hits at least
	int hitForm     = 0;    //0 decays, 1 square
	bool hitStrength = true;//the height follows the loudness of the hit
};
//returns the number of hits (hit mode), else 0; out has one value per frame
int AudioShapeCurve( const AudioFrames& fr, const AudioShape& sh, std::vector< float >& out );
}//namespace ls
