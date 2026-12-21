// SPDX-License-Identifier: GPL-3.0-only
// Original connection score. Run "node tools/gen_biotron_cue.cjs" to regenerate
// the firmware asset. The normal build does not require Node or an audio library.
const fs = require('node:fs');
const path = require('node:path');
const {execFileSync} = require('node:child_process');
const CHARGE=300, BURST=1500, GROW=1700, TITLE=2700, EXIT=4600, END=5200;
const STARS=[61,65,69,73,77].map(frame=>frame*1000/30);
function makeScore(ctx) {
  const rate = ctx.sampleRate, frames = Math.round(END * rate / 1000);
  const buffer = ctx.createBuffer(2, frames, rate);
  const L = buffer.getChannelData(0), R = buffer.getChannelData(1);
  const tau = 2 * Math.PI, sample = ms => Math.round(ms * rate / 1000);
  const hz = key => 440 * 2 ** ((key - 69) / 12);
  const ease = x => x <= 0 ? 0 : x >= 1 ? 1 : x*x*(3-2*x);

  // Two sine operators. Each note loses upper partials before its body fades.
  function voice(ms, key, gain, pan, length, attack, decay, ratio, index, detune=0) {
    const start = sample(ms), stop = Math.min(frames, sample(ms + length));
    const step = tau * (hz(key) + detune) / rate;
    const left = gain * Math.sqrt(1-pan), right = gain * Math.sqrt(1+pan);
    const body = Math.exp(-1000 / (rate * decay));
    const colour = Math.exp(-3800 / (rate * decay));
    const release = Math.min(180, length * .25);
    let amp = 1, mod = index;
    for (let i=start; i<stop; ++i) {
      const p = (i-start) * step, t = (i-start) * 1000 / rate;
      const env = ease(t / attack) * ease((length-t) / release);
      const y = amp * env * Math.sin(p + mod * Math.sin(p * ratio));
      L[i] += left * y;
      R[i] += right * y;
      amp *= body;
      mod *= colour;
    }
  }

  // Sweep the bandpass upward into the reveal. The puff opens in reverse.
  let seed = 802;
  function wind(begin, end, from, to, gain, attack, decay) {
    let low = 0, band = 0;
    const a = sample(begin), b = sample(end);
    const step = (to/from) ** (1/(b-a));
    let freq = from;
    for (let i=a; i<b; ++i) {
      seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
      const f = 2 * Math.sin(Math.PI * freq / rate);
      low += f * band;
      band += f * (seed/2147483648 - 1 - low - .48*band);
      const t = (i-a)*1000/rate;
      const env = ease(t/attack) * ease((end-begin-t)/28) * Math.exp(-t/decay);
      const y = gain * band * env;
      L[i] += y;
      R[i] += y;
      freq *= step;
    }
  }
  const hush=BURST-60;
  wind(CHARGE, hush, 220, 3100, .22, hush-CHARGE, 5000);
  const ticks = [0,192,368,526,667,792,899,987,1058,1114,1158];
  ticks.forEach((at,j) =>
    voice(CHARGE+at*.94, [57,59,62,64,66,69,71,74,76,78,81][j],
          .11+j*.006, .23*Math.sin(j*1.7), Math.min(115,hush-CHARGE-at*.94), 3, 29, 2, 1.25));

  // A soft landing on D2 under the spread Dmaj9 bells.
  let phase = 0;
  for (let i=sample(BURST); i<sample(BURST+680); ++i) {
    const t = (i-sample(BURST))/rate;
    phase += tau * (hz(38)+86*Math.exp(-t*27)) / rate;
    const y = .43 * Math.sin(phase) * ease(t/.009) * Math.exp(-t*7.7) * ease((.68-t)/.14);
    L[i] += y;
    R[i] += y;
  }
  wind(BURST, BURST+430, 2700, 240, .34, 12, 107);
  [50,57,61,64,66,81].forEach((key,j) =>
    voice(BURST, key, [.29,.22,.18,.15,.17,.085][j],
          [0,-.28,.34,-.48,.18,.49][j], 1850, 9, 470, 2.005, 1.36));

  STARS.forEach((at,j) =>
    voice(at, [74,76,78,81,83][j], .31, (j-2)*.24,
          j===4 ? 2070 : 1060, 6, j===4 ? 545 : 266, 3.015, .71));

  // Keep the bass centred. Spread the treble with a slight detune.
  voice(TITLE+35, 38, .11, 0, END-TITLE-35, 720, 3300, 1.999, .7);
  voice(TITLE+315, 62, .085, 0, END-TITLE-315, 830, 2800, 2.007, .4);
  [50,57,66,71,76,81,90].forEach((key,j) => {
    const at = TITLE + 72*j;
    const level = [.20,.145,.106,.090,.068,.040,.017][j];
    for (const side of [-1,1])
      voice(at, key, level, side*.61, END-at, 565, 4500,
            1.999, .56, side*(.05+.037*j*j));
  });

  // Short cross echoes with treble loss, then fade the entire tail on exit.
  const a = sample(117), b = sample(161);
  const cut=sample(hush),hit=sample(BURST),release=sample(12);
  let l = 0, r = 0, peak = 0;
  for (let i=0; i<frames; ++i) {
    // Close the echo return too. No delayed charge ticks under the chord.
    if (i===cut) l=r=0;
    const start=i>=cut?hit:0;
    if (i>=start+a) l += .29*(R[i-a]-l);
    if (i>=start+b) r += .29*(L[i-b]-r);
    const fade = i<hit?ease((cut-i)/release):
                 ease((frames-i)/(frames-sample(EXIT)));
    L[i] = (L[i]+.21*l)*fade;
    R[i] = (R[i]+.19*r)*fade;
    peak = Math.max(peak, Math.abs(L[i]), Math.abs(R[i]));
  }
  const master = 10 ** (-14/20) / peak;
  for (let i=0; i<frames; ++i) {
    L[i] *= master;
    R[i] *= master;
  }
  return buffer;
}

const rate = 44100;
const score = makeScore({
  sampleRate: rate,
  createBuffer(n,len) {
    const samples = Array.from({length:n}, () => new Float32Array(len));
    return {getChannelData(i) {return samples[i];}};
  }
});
const L=score.getChannelData(0), R=score.getChannelData(1);
if (process.argv[2]==='--raw') {
  const raw=Buffer.alloc(8*L.length);
  for(let i=0;i<L.length;i++){
    raw.writeFloatLE(L[i],8*i);
    raw.writeFloatLE(R[i],8*i+4);
  }
  process.stdout.write(raw);
  process.exitCode=0;
} else {
  // Keep the full stereo image. The side has much less treble than the mid.
  // A zero-phase windowed sinc precedes the two integer-rate decimators.
  const skip=rate*28/100;
  function channel(factor, sign, gain) {
    const half=10*factor, cutoff=.91/factor;
    const kernel=Array.from({length:2*half+1}, (_,j)=>{
      const x=(j-half)*Math.PI, w=x/half;
      return (.42+.5*Math.cos(w)+.08*Math.cos(2*w))*(x?Math.sin(x*cutoff)/x:cutoff);
    });
    const count=(L.length-skip)/factor;
    const raw=Buffer.alloc(count*2);
    for (let i=0;i<count;i++) {
      let y=0;
      for(let j=0,k=skip+i*factor-half;j<kernel.length && k<L.length;j++,k++)
        y+=kernel[j]*(L[k]+sign*R[k]);
      const value=Math.round(y*16384*gain);
      if(Math.abs(value)>32767) throw Error('clipped');
      raw.writeInt16LE(value,i*2);
    }
    return raw;
  }
  const input=Buffer.concat([channel(3,1,4),channel(6,-1,8)]);
  const out=execFileSync('python3',['-c',`
import sys,struct,sampleio
raw=sys.stdin.buffer.read()
def emit(kind,name,nums):
    print('static const %s %s[%d] = {' % (kind,name,len(nums)))
    for i in range(0,len(nums),24):
        print('    '+','.join(map(str,nums[i:i+24]))+',')
    print('};')
print('/* SPDX-License-Identifier: GPL-3.0-only\\n * Generated with tools/gen_biotron_cue.cjs. Mid and side, IMA ADPCM. */')
emit('int16_t','bio_step',sampleio.IMA_STEP)
emit('int8_t','bio_adj',sampleio.IMA_IDX)
b=len(raw)*2//3
for name,part in [('bio_mid',raw[:b]),('bio_side',raw[b:])]:
    x=struct.unpack('<%dh'%(len(part)//2),part)
    emit('uint8_t',name,sampleio.ima_encode(x,0)[0])
`],{cwd:__dirname,input});
  fs.writeFileSync(path.resolve(__dirname,'../firmware/src/cf_bio_cue.h'),out);
}
