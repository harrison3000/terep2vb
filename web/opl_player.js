// The sound's AudioWorklet (see terep2.js): runs the AdLib emulator
// (Nuked-OPL3, opl.wasm, its WebAssembly.Module given by the page in
// processorOptions) and asks it for the samples of each render quantum.
// Messages: Uint32Array of the game's AdLib writes, reg << 8 | value, or
// RESET (the chip as just switched on); a write is heard from the next
// quantum on.  Nothing is allocated here while playing: the chip's samples
// are read through one view of its memory (which never grows).
const RESET = 0x80000000;

class OplPlayer extends AudioWorkletProcessor {
    constructor(options) {
        super();
        const opl = new WebAssembly.Instance(options.processorOptions.module, {}).exports;
        this.opl = opl;
        this.max = opl.opl_max_frames();
        this.samples = new Int16Array(opl.memory.buffer, opl.opl_samples(), this.max * 2);
        opl.opl_reset(sampleRate);
        this.port.onmessage = (e) => {
            for (const w of e.data) {
                if (w & RESET)
                    opl.opl_reset(sampleRate);
                else
                    opl.opl_write(w >>> 8, w & 0xff);
            }
        };
    }
    process(inputs, outputs) {
        const [l, r] = outputs[0];
        const s = this.samples;
        for (let at = 0; at < l.length; ) {
            const n = Math.min(l.length - at, this.max);
            this.opl.opl_generate(n);
            for (let i = 0; i < n; i++, at++) {
                l[at] = s[2 * i] / 32768;
                r[at] = s[2 * i + 1] / 32768;
            }
        }
        return true;
    }
}
registerProcessor('opl-player', OplPlayer);
