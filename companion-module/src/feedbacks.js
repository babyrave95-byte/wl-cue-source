'use strict'
const F = require('./fields')
const { C } = F

const STATES = F.list([
  ['playing', 'Playing, paused or waiting'], ['running', 'Running'], ['paused', 'Paused'], ['waiting', 'Waiting to start (pre-wait)'], ['fading', 'Fading out'], ['stopped', 'Not playing'],
])
const isState = (run, state) => (state === 'stopped' ? !run : !!run && (state === 'playing' || (state === 'fading' ? run.fading : run.state === state)))

/** Progress bar along the top of the button, clear of the text. */
function barStyle(image, progress, colour) {
  if (!image || typeof progress !== 'number') return {}
  const width = image.width, height = Math.max(3, Math.round(image.height * 0.08)), full = Math.round((width * progress) / 100)
  const buf = Buffer.alloc(width * height * 4)
  for (let i = 0; i < width * height; i++) buf.writeUInt32BE((((i % width < full ? colour : C.track) << 8) | 0xff) >>> 0, i * 4)
  return { imageBuffer: buf.toString('base64'), imageBufferEncoding: { pixelFormat: 'RGBA' }, imageBufferPosition: { x: 0, y: 0, width, height } }
}

/** Which feedbacks depend on what, so that only those are worked out again. Several need both: which cue it is, and what it does. */
const USES = {
  state: ['listshown', 'liststate', 'listend', 'listbar', 'cuestate', 'cuestandby', 'cuebar', 'anyplaying', 'anypaused', 'timebelow', 'timebar', 'nosignal', 'endoflist', 'live', 'masterlevel', 'error'],
  show: ['listshown', 'liststate', 'listend', 'listbar', 'cuestate', 'cuestandby', 'cuebar', 'timebelow', 'timebar', 'endoflist', 'cuedisarmed', 'cuecolour', 'edited', 'test'],
}

function getFeedbacks({ data, isConnected }) {
  const boolean = (name, options, defaultStyle, callback) => ({ type: 'boolean', name, options, defaultStyle, callback: (f, context) => callback(f.options, context) })
  const parse = (context, v) => context.parseVariablesInString(String(v ?? ''))
  const cueOf = async (o, context) => F.findCue(data, await parse(context, o.cue))
  const listOf = async (o, context) => F.findList(data, await parse(context, o.list))
  const green = { bgcolor: C.green, color: C.white }, amber = { bgcolor: C.standby, color: C.black }, red = { bgcolor: C.red, color: C.white }
  const barColour = (run) => (run.state === 'running' ? C.green : C.standby)

  return {
    connected: boolean('Connected to WL Cue', [], green, () => isConnected()),

    cuestate: boolean('Cue: state', [F.cue(data), F.dropdown('state', 'State', STATES)], green, async (o, context) => {
      const c = await cueOf(o, context)
      return !!c && !!data.state && isState(F.playOf(data, c), o.state)
    }),
    cuestandby: boolean('Cue: is standing by', [F.cue(data)], amber, async (o, context) => { const c = await cueOf(o, context); return !!c && data.state?.standby === c.id }),
    cuedisarmed: boolean('Cue: is disarmed', [F.cue(data)], { color: C.dim }, async (o, context) => (await cueOf(o, context))?.armed === false),
    cuecolour: { type: 'advanced', name: 'Cue: text in the colour of the cue', options: [F.cue(data)], callback: async ({ options: o }, context) => { const c = await cueOf(o, context); return c?.color ? { color: F.rgb(c.color) } : {} } },
    cuebar: { type: 'advanced', name: 'Cue: progress bar', options: [F.cue(data)], callback: async ({ options: o, image }, context) => { const r = F.playOf(data, await cueOf(o, context)); return r ? barStyle(image, r.progress, barColour(r)) : {} } },

    listshown: boolean('Cue list: is shown', [F.cueList(data)], { bgcolor: C.blue, color: C.white }, async (o, context) => { const l = await listOf(o, context); return !!l && data.state?.list === l.id }),
    liststate: boolean('Cue list: state', [F.cueList(data), F.dropdown('state', 'State', STATES)], green, async (o, context) => {
      const l = await listOf(o, context), runs = F.runsOf(data, l)
      return !!l && !!data.state && (o.state === 'stopped' ? !runs.length : runs.some((r) => isState(r, o.state)))
    }),
    listend: boolean('Cue list: at the end', [F.cueList(data)], { color: C.dim }, async (o, context) => { const l = await listOf(o, context); return !!l && !!data.state && !F.standbyOf(data, l) }),
    listbar: { type: 'advanced', name: 'Cue list: progress bar', options: [F.cueList(data)], callback: async ({ options: o, image }, context) => { const r = F.current(data, F.runsOf(data, await listOf(o, context))); return r ? barStyle(image, r.progress, barColour(r)) : {} } },

    anyplaying: boolean('Something is playing', [], green, () => !!data.state?.running.length),
    anypaused: boolean('Something is paused', [], amber, () => !!data.state?.running.some((r) => r.state === 'paused')),
    timebelow: boolean('Time: less left than, on the current cue', [F.number('seconds', 'Seconds', 10, 1, 36000)], amber, (o) => {
      const r = F.current(data)
      return !!r && r.state !== 'waiting' && r.left !== undefined && r.left <= Number(o.seconds)
    }),
    timebar: { type: 'advanced', name: 'Time: progress bar for the current cue', options: [], callback: ({ image }) => { const r = F.current(data); return r ? barStyle(image, r.progress, barColour(r)) : {} } },
    nosignal: boolean('An NDI cue has no signal', [], red, () => !!data.state?.running.some((r) => !r.signal)),
    endoflist: boolean('Standby: end of the cue list', [], { color: C.dim }, () => !!data.state && !F.cuesOf(data).some((c) => c.id === data.state.standby)),

    live: boolean('Outputs: live on screens', [], red, () => !!data.state?.live),
    test: boolean('Outputs: test picture is on', [F.output(data)], amber, (o) => !!data.show?.outputs[Number(o.output) - 1]?.test),
    masterlevel: boolean('Master level is not', [F.number('db', 'dB', 0, -60, 12, { step: 0.5 })], amber, (o) => !!data.state && Math.abs(data.state.master - Number(o.db)) > 0.05),
    edited: boolean('Show: has changes that are not saved', [], amber, () => !!data.show?.dirty),
    error: boolean('WL Cue shows an error', [], red, () => !!data.state?.error),
  }
}

module.exports = { getFeedbacks, USES }
