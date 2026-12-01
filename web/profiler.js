// The timing graph (debug, OpenGL renderer): how long each phase of the frame
// takes on the GPU (EXT_disjoint_timer_query_webgl2) and on the CPU
// (performance.now), as a graph of the last frames over the game.
//
// The module marks the phases with the import gl.profPhase(name) (rz_gl.h,
// web.hpp): from that call on the work is that phase's, until the next mark.
// The page marks its own ("page", after web_advance) and ends the frame
// (endFrame) when one was drawn; the phases of animation frames that drew
// nothing (physics only) go with the next drawn one.  Only one timer query
// can be open at a time, so the phases do not nest: each mark ends the last
// one's query and opens its own.  The GPU's results come some frames later;
// a "disjoint" (the GPU's clock jumped: another program, power saving) throws
// away the ones still waiting.

// The phases, in the frame's order: their colours are the validated
// categorical palette (dark), in its order, adjacent in the stack as here.
const PHASES = [
    ['physics', '#338ced'],         // web_advance's physics ticks (and gl_tick)
    ['game', '#e76624'],            // OPL3 sound, gl_frame's update, the texts
    ['prepare', '#00a888'],         // the camera, the objects' buffers (prepareObjects)
    ['shadows', '#d28e05'],         // the shadow maps
    ['terrain', '#e24d8b'],         // clear, frame uniforms, terrain and skirt
    ['cars', '#0aac23'],            // objects, wheels, wheel faces
    ['effects', '#9887ef'],         // sky, glass, sprites, wall
    ['page', '#eb6263'],            // the page's JS after the frame (texts, minimap, sound)
];
const INDEX = new Map(PHASES.map(([name], i) => [name, i]));
const HISTORY = 240;                // frames in the graph
const AVERAGE = 60;                 // frames in the table's averages
const INK = '#efefef', INK2 = '#9c9c9c', GRID = '#303030', SURFACE = 'rgba(25,25,25,0.85)';

export function createProfiler() {
    let gl = null, ext = null;
    let on = false;
    const queryPool = [];
    let frame = null;               // the frame being measured: { cpu: Float64Array, queries: [[phase, query]] }
    let current = -1, since = 0;    // the open phase and when it started (CPU)
    let openQuery = null;
    const pending = [];             // frames whose GPU results have not come
    // history: per frame, the phases' times (ms); NaN: GPU not measured
    const gpuHist = [], cpuHist = [], frameMs = [];
    let lastEnd = 0;
    let canvas = null;

    function newFrame() {
        return { cpu: new Float64Array(PHASES.length), queries: [] };
    }

    function closePhase(now) {
        if (current < 0)
            return;
        frame.cpu[current] += now - since;
        if (openQuery) {
            gl.endQuery(ext.TIME_ELAPSED_EXT);
            frame.queries.push([current, openQuery]);
            openQuery = null;
        }
        current = -1;
    }

    // A phase starts (null: none, the frame's work stops here)
    function phase(name) {
        if (!on)
            return;
        const now = performance.now();
        frame ??= newFrame();
        closePhase(now);
        if (name == null)
            return;
        const i = INDEX.get(name);
        if (i === undefined)
            return;
        current = i;
        since = now;
        if (ext) {
            openQuery = queryPool.pop() ?? gl.createQuery();
            gl.beginQuery(ext.TIME_ELAPSED_EXT, openQuery);
        }
    }

    // The GPU results that came, oldest first; all of them thrown away after a disjoint
    function collect() {
        if (!ext)
            return;
        const disjoint = gl.getParameter(ext.GPU_DISJOINT_EXT);
        while (pending.length) {
            const f = pending[0];
            const last = f.queries[f.queries.length - 1][1];
            if (!disjoint && !gl.getQueryParameter(last, gl.QUERY_RESULT_AVAILABLE))
                break;
            pending.shift();
            const t = new Float64Array(PHASES.length);
            for (const [i, q] of f.queries) {
                if (!disjoint)
                    t[i] += gl.getQueryParameter(q, gl.QUERY_RESULT) / 1e6;
                queryPool.push(q);
            }
            if (!disjoint)
                push(gpuHist, t);
        }
        if (pending.length > 16) {  // results that never come (lost context...)
            for (const f of pending.splice(0))
                for (const [, q] of f.queries)
                    queryPool.push(q);
        }
    }

    function push(hist, value) {
        hist.push(value);
        if (hist.length > HISTORY)
            hist.shift();
    }

    // A frame was drawn: its phases close
    function endFrame() {
        if (!on)
            return;
        const now = performance.now();
        frame ??= newFrame();
        closePhase(now);
        push(cpuHist, frame.cpu);
        if (frame.queries.length)
            pending.push(frame);
        frame = null;
        if (lastEnd)
            push(frameMs, now - lastEnd);
        lastEnd = now;
        collect();
        draw();
    }

    // The averages (ms per phase) of the last frames of a history
    function average(hist) {
        const a = new Float64Array(PHASES.length);
        const n = Math.min(AVERAGE, hist.length);
        for (let k = hist.length - n; k < hist.length; k++)
            for (let i = 0; i < a.length; i++)
                a[i] += hist[k][i] / n;
        return a;
    }
    const sum = (a) => a.reduce((s, v) => s + v, 0);

    // One graph: a column per frame, the phases stacked (bottom: the first),
    // with the lines of 60 and 30 Hz
    function graph(c, hist, x, y, w, h, scale, title) {
        c.fillStyle = INK2;
        c.font = '11px monospace';
        c.textBaseline = 'bottom';
        c.fillText(title, x, y - 2);
        c.strokeStyle = GRID;
        c.lineWidth = 1;
        c.fillStyle = INK2;
        c.textBaseline = 'middle';
        for (const ms of [1000 / 60, 1000 / 30]) {
            if (ms > scale)
                continue;
            const ly = Math.round(y + h - ms / scale * h) + 0.5;
            c.beginPath();
            c.moveTo(x, ly);
            c.lineTo(x + w, ly);
            c.stroke();
            c.fillText(ms.toFixed(1), x + w + 3, ly);
        }
        const bw = w / HISTORY;
        for (let k = 0; k < hist.length; k++) {
            const t = hist[k];
            const bx = x + (HISTORY - hist.length + k) * bw;
            let by = y + h;
            for (let i = 0; i < t.length; i++) {
                const bh = Math.min(t[i], scale) / scale * h;
                if (bh <= 0)
                    continue;
                c.fillStyle = PHASES[i][1];
                c.fillRect(bx, by - bh, Math.max(bw, 1), bh);
                by -= bh;
                if (by <= y)
                    break;
            }
        }
        c.strokeStyle = '#474747';
        c.beginPath();
        c.moveTo(x, y + h + 0.5);
        c.lineTo(x + w, y + h + 0.5);
        c.stroke();
    }

    function draw() {
        if (!canvas)
            return;
        const W = 360, H = ext ? 362 : 268, dpr = devicePixelRatio || 1;
        if (canvas.width !== Math.round(W * dpr) || canvas.height !== Math.round(H * dpr)) {
            canvas.width = Math.round(W * dpr);
            canvas.height = Math.round(H * dpr);
            canvas.style.width = W + 'px';
            canvas.style.height = H + 'px';
        }
        const c = canvas.getContext('2d');
        c.setTransform(dpr, 0, 0, dpr, 0, 0);
        c.clearRect(0, 0, W, H);
        c.fillStyle = SURFACE;
        c.fillRect(0, 0, W, H);

        const gpu = average(gpuHist), cpu = average(cpuHist);
        const fms = frameMs.length ? frameMs.slice(-AVERAGE).reduce((s, v) => s + v, 0) / Math.min(AVERAGE, frameMs.length) : 0;
        // the scale: at least 20 ms, else the largest frame shown, in steps of 10
        let top = 20;
        for (const hist of [gpuHist, cpuHist])
            for (const t of hist)
                top = Math.max(top, sum(t));
        top = Math.min(Math.ceil(top / 10) * 10, 100);

        c.fillStyle = INK;
        c.font = 'bold 12px monospace';
        c.textBaseline = 'top';
        c.fillText(`frame ${fms.toFixed(1)} ms (${fms ? (1000 / fms).toFixed(0) : '-'} fps)`, 8, 6);
        c.font = '12px monospace';
        c.fillText(ext ? `GPU ${sum(gpu).toFixed(2)} ms   CPU ${sum(cpu).toFixed(2)} ms`
                       : `CPU ${sum(cpu).toFixed(2)} ms   (no GPU timer)`, 8, 22);

        const gw = HISTORY, gx = 8;
        if (ext)
            graph(c, gpuHist, gx, 56, gw, 70, top, `GPU (ms, scale ${top})`);
        graph(c, cpuHist, gx, ext ? 150 : 56, gw, 70, top, `CPU (ms, scale ${top})`);

        // the table: phase, GPU, CPU (averages of the last AVERAGE frames)
        let ty = ext ? 232 : 140;
        c.font = '11px monospace';
        c.textBaseline = 'top';
        c.fillStyle = INK2;
        c.fillText('phase', 24, ty);
        c.textAlign = 'right';
        c.fillText('GPU ms', 250, ty);
        c.fillText('CPU ms', 330, ty);
        c.textAlign = 'left';
        ty += 15;
        for (let i = 0; i < PHASES.length; i++, ty += 14) {
            c.fillStyle = PHASES[i][1];
            c.fillRect(8, ty + 1, 10, 10);
            c.fillStyle = INK;
            c.fillText(PHASES[i][0], 24, ty);
            c.textAlign = 'right';
            c.fillText(ext ? gpu[i].toFixed(2) : '-', 250, ty);
            c.fillText(cpu[i].toFixed(2), 330, ty);
            c.textAlign = 'left';
        }
    }

    return {
        // gl: the game's WebGL 2 context (null until there is one)
        setContext(context) {
            if (gl === context)
                return;
            gl = context;
            ext = gl?.getExtension('EXT_disjoint_timer_query_webgl2') ?? null;
            queryPool.length = 0;
            pending.length = 0;
        },
        // on/off; canvas: where the graph is drawn
        enable(value, graphCanvas) {
            canvas = graphCanvas;
            if (value === on)
                return;
            on = value;
            canvas.hidden = !on;
            if (!on) {
                if (frame)
                    closePhase(performance.now());
                frame = null;
            }
            gpuHist.length = cpuHist.length = frameMs.length = 0;
            lastEnd = 0;
        },
        get enabled() { return on; },
        phase,
        endFrame,
    };
}
