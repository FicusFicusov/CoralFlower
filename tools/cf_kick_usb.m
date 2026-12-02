// SPDX-License-Identifier: GPL-3.0-only
// Record the existing native CoreAudio input format of the CoralFlower USB device.
// One I/O callback, no changes to system defaults, sample rate, buffer size or gain.
#import <Foundation/Foundation.h>
#import <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <math.h>
#include <unistd.h>

typedef struct {
    UInt64 host;
    Float64 sample;
    UInt32 frames, flags;
} Chunk;

static Chunk timeline[64000];
static float *pcm;
static UInt32 wanted, used, chunks;
static _Atomic int finished, started;
static _Atomic unsigned published;

static OSStatus collect(AudioObjectID device, const AudioTimeStamp *now,
        const AudioBufferList *input, const AudioTimeStamp *stamp,
        AudioBufferList *output, const AudioTimeStamp *outTime, void *context)
{
    if (atomic_load(&finished) || !input || !input->mNumberBuffers || !input->mBuffers[0].mData)
        return noErr;
    const AudioBuffer *a = &input->mBuffers[0];
    bool packed = input->mNumberBuffers == 1 && a->mNumberChannels == 2;
    bool planar = input->mNumberBuffers == 2 && a->mNumberChannels == 1 &&
        input->mBuffers[1].mNumberChannels == 1 && input->mBuffers[1].mData &&
        input->mBuffers[1].mDataByteSize == a->mDataByteSize;
    const UInt32 stride = packed ? 8 : 4;
    const UInt32 required = kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid;
    if ((!packed && !planar) || !a->mDataByteSize || a->mDataByteSize % stride ||
            !stamp || (stamp->mFlags & required) != required || chunks >= 64000) {
        atomic_store(&finished, -1);
        return noErr;
    }
    UInt32 n = a->mDataByteSize / stride;
    timeline[chunks++] = (Chunk){stamp->mHostTime, stamp->mSampleTime, n, stamp->mFlags};
    if (n > wanted - used)
        n = wanted - used;
    if (packed)
        memcpy(pcm + used * 2, a->mData, n * 8);
    else {
        const float *l = a->mData, *r = input->mBuffers[1].mData;
        for (UInt32 i = 0; i < n; ++i) {
            pcm[2u * (used + i)] = l[i];
            pcm[2u * (used + i) + 1u] = r[i];
        }
    }
    used += n;
    atomic_store(&published, used);
    if (chunks == 1)
        atomic_store(&started, 1);
    if (used == wanted)
        atomic_store(&finished, 1);
    return noErr;
}

static void notify_silence(unsigned minimum)
{
    static unsigned inspected, silent;
    // Scan only fully published host samples. Wake the MIDI observer once
    // per digital-zero episode. The CoreAudio callback never waits on it.
    unsigned available = atomic_load(&published);
    for (; inspected < available; ++inspected) {
        if (pcm[2u*inspected] == 0 && pcm[2u*inspected+1u] == 0) {
            ++silent;
        } else {
            if (silent >= minimum) {
                printf("zero %u\n", inspected - silent);
                fflush(stdout);
            }
            silent = 0;
        }
    }
}

static AudioObjectID findInput(void)
{
    AudioObjectPropertyAddress q = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 bytes = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &q, 0, NULL, &bytes) || !bytes)
        return 0;
    NSMutableData *ids = [NSMutableData dataWithLength:bytes];
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &q, 0, NULL, &bytes, ids.mutableBytes))
        return 0;
    AudioObjectID device = 0;
    unsigned matches = 0;
    q.mSelector = kAudioObjectPropertyName;
    for (unsigned i = 0; i < bytes / sizeof(AudioObjectID); ++i) {
        AudioObjectID id = ((const AudioObjectID *)ids.bytes)[i];
        UInt32 size = sizeof(CFStringRef);
        CFStringRef name = NULL;
        if (!AudioObjectGetPropertyData(id, &q, 0, NULL, &size, &name) && name) {
            if ([(__bridge NSString *)name isEqualToString:@"CoralFlower In"]) {
                device = id;
                ++matches;
            }
            CFRelease(name);
        }
    }
    if (matches != 1) {
        fprintf(stderr, "Expected one CoralFlower In device, found %u\n", matches);
        return 0;
    }
    q.mSelector = kAudioDevicePropertyTransportType;
    UInt32 transport = 0, size = sizeof(transport);
    if (AudioObjectGetPropertyData(device, &q, 0, NULL, &size, &transport) || transport != kAudioDeviceTransportTypeUSB) {
        fprintf(stderr, "CoralFlower In is not an identifiable USB device\n");
        return 0;
    }
    return device;
}

static int save(NSString *path, unsigned rate)
{
    NSMutableData *samples = [NSMutableData dataWithLength:(NSUInteger)used * 4u];
    int16_t *out = samples.mutableBytes;
    for (unsigned i = 0; i < used * 2u; ++i) {
        float v = pcm[i] * 32768.0f;
        if (!isfinite(v) || v < -32768 || v > 32767 || truncf(v) != v) {
            fprintf(stderr, "Input is not lossless PCM16 at sample %u\n", i);
            return 10;
        }
        out[i] = (int16_t)v;
    }
    // All supported macOS targets are little endian, as is this WAV.
    uint32_t riff = (uint32_t)samples.length + 36u, fmt = 16, hz = rate, bps = rate * 4u;
    uint16_t code = 1, ch = 2, block = 4, bits = 16;
    NSMutableData *wav = [NSMutableData dataWithBytes:"RIFF" length:4];
    [wav appendBytes:&riff length:4]; [wav appendBytes:"WAVEfmt " length:8];
    [wav appendBytes:&fmt length:4]; [wav appendBytes:&code length:2]; [wav appendBytes:&ch length:2];
    [wav appendBytes:&hz length:4]; [wav appendBytes:&bps length:4]; [wav appendBytes:&block length:2];
    [wav appendBytes:&bits length:2]; [wav appendBytes:"data" length:4];
    uint32_t len = (uint32_t)samples.length;
    [wav appendBytes:&len length:4]; [wav appendData:samples];
    if (![wav writeToFile:[path stringByAppendingPathComponent:@"FM1-rc20-usb.wav"] atomically:YES]) return 11;
    FILE *f = fopen([[path stringByAppendingPathComponent:@"audio-callbacks.tsv"] fileSystemRepresentation], "w");
    if (!f) return 12;
    fprintf(f, "host_ticks\tsample_time\tframes\tflags\n");
    for (unsigned i = 0; i < chunks; ++i)
        fprintf(f, "%llu\t%.0f\t%u\t%u\n", timeline[i].host, timeline[i].sample, timeline[i].frames, timeline[i].flags);
    if (fclose(f)) return 13;
    mach_timebase_info_data_t clock;
    mach_timebase_info(&clock);
    NSDictionary *info = @{@"device":@"CoralFlower In", @"transport":@"USB", @"rate":@(rate), @"channels":@2,
        @"frames":@(used), @"wanted":@(wanted), @"callbacks":@(chunks), @"malformed":@(atomic_load(&finished) < 0),
        @"mach_numer":@(clock.numer), @"mach_denom":@(clock.denom)};
    NSData *json = [NSJSONSerialization dataWithJSONObject:info options:0 error:NULL];
    return [json writeToFile:[path stringByAppendingPathComponent:@"audio-format.json"] atomically:YES] ? 0 : 14;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc != 2) return 2;
        AudioObjectID device = findInput();
        if (!device) return 3;
        AudioObjectPropertyAddress q = {kAudioDevicePropertyStreamFormat, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
        AudioStreamBasicDescription fmt = {0};
        UInt32 size = sizeof(fmt);
        if (AudioObjectGetPropertyData(device, &q, 0, NULL, &size, &fmt) ||
                fmt.mFormatID != kAudioFormatLinearPCM || !(fmt.mFormatFlags & kAudioFormatFlagIsFloat) ||
                fmt.mBitsPerChannel != 32 || fmt.mChannelsPerFrame != 2 || (fmt.mSampleRate != 48000 && fmt.mSampleRate != 44100)) {
            fprintf(stderr, "CoralFlower input must expose its native 44.1 or 48 kHz stereo Float32 stream\n");
            return 4;
        }
        wanted = (unsigned)fmt.mSampleRate * 24;
        pcm = calloc((size_t)wanted * 2u, sizeof(float));
        if (!pcm) return 5;
        AudioDeviceIOProcID proc = NULL;
        OSStatus rc = AudioDeviceCreateIOProcID(device, collect, NULL, &proc);
        if (!rc) rc = AudioDeviceStart(device, proc);
        if (rc) {
            fprintf(stderr, "CoreAudio start failed (%d)\n", (int)rc);
            if (proc) AudioDeviceDestroyIOProcID(device, proc);
            return 6;
        }
        bool reported = false;
        unsigned minimum = ((unsigned)fmt.mSampleRate + 999u) / 1000u;
        for (unsigned i = 0; i < 3400 && !atomic_load(&finished); ++i) {
            if (!reported && atomic_load(&started)) {
                puts("recording"); fflush(stdout);
                reported = true;
            }
            notify_silence(minimum);
            usleep(10000);
        }
        AudioDeviceStop(device, proc);
        AudioDeviceDestroyIOProcID(device, proc);
        notify_silence(minimum);
        rc = save([NSString stringWithUTF8String:argv[1]], (unsigned)fmt.mSampleRate);
        free(pcm);
        return rc ? (int)rc : (atomic_load(&finished) == 1 ? 0 : 7);
    }
}
