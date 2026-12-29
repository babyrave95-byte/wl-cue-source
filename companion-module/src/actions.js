'use strict'
const F = require('./fields')

/** All actions. `send(cmd, args)` talks to WL Cue, `data` is what it last told us. */
function getActions({ data, send, warn }) {
  const say = async (context, value) => (await context.parseVariablesInString(String(value ?? ''))).trim()
  /** A number typed by the user, or found in a variable. */
  const num = async (context, value, what) => {
    const s = (await say(context, value)).replace(',', '.')
    if (s && Number.isFinite(Number(s))) return Number(s)
    warn(`${what}: "${s}" is not a number`)
    return null
  }
  const plain = (name, cmd, args, description) => ({ name, options: [], ...(description ? { description } : {}), callback: () => send(cmd, args) })
  const onOff = F.dropdown('on', 'Do', F.ON_OFF)
  const fade = F.text('fade', 'Fade out, seconds', '0')

  return {
    // ---------- show ----------
    go: plain('GO', 'go', {}, 'Starts the standby cue and moves on, like Space in WL Cue. A second GO within the time under GO protection is ignored.'),
    stopall: plain('Stop all: fade out', 'stopAll', {}, 'Like Esc: fades out everything. Press again during the fade to stop at once.'),
    stopnow: plain('Stop all: at once', 'stopNow', {}),
    pauseall: { name: 'Pause all', options: [onOff], callback: ({ options: o }) => send('pauseAll', { on: F.onOff(o.on) }) },

    // ---------- standby ----------
    standbymove: { name: 'Standby: move up or down', options: [F.number('by', 'Steps (below 0 is up)', 1, -100, 100)], callback: ({ options: o }) => send('standby.move', { by: Number(o.by) }) },
    standbyset: { name: 'Standby: choose cue', options: [F.cue(data)], callback: async ({ options: o }, context) => send('standby.set', { cue: await say(context, o.cue) }) },
    standbyfirst: plain('Standby: go to the first cue', 'standby.first', {}),

    // ---------- cue lists ----------
    listshow: { name: 'Cue list: show', description: 'Changes the list in WL Cue. What plays goes on, and GO then follows this list', options: [F.cueList(data)], callback: async ({ options: o }, context) => send('list.show', { list: await say(context, o.list) }) },
    listmove: { name: 'Cue list: show next or previous', options: [F.number('by', 'Steps (below 0 is to the left)', 1, -100, 100)], callback: ({ options: o }) => send('list.move', { by: Number(o.by) }) },
    listgo: { name: 'Cue list: GO', description: 'Starts the standby cue in this list and moves on, without showing the list', options: [F.cueList(data)], callback: async ({ options: o }, context) => send('list.go', { list: await say(context, o.list) }) },
    liststop: {
      name: 'Cue list: stop', options: [F.cueList(data), fade],
      callback: async ({ options: o }, context) => { const s = await num(context, o.fade, 'Fade out'); if (s !== null) send('list.stop', { list: await say(context, o.list), fade: s }) },
    },
    listpause: { name: 'Cue list: pause', options: [F.cueList(data), onOff], callback: async ({ options: o }, context) => send('list.pause', { list: await say(context, o.list), on: F.onOff(o.on) }) },

    // ---------- one cue ----------
    cuestart: { name: 'Cue: start', description: 'Starts this cue without moving standby', options: [F.cue(data)], callback: async ({ options: o }, context) => send('cue.start', { cue: await say(context, o.cue) }) },
    cuestop: {
      name: 'Cue: stop', options: [F.cue(data), fade],
      callback: async ({ options: o }, context) => { const s = await num(context, o.fade, 'Fade out'); if (s !== null) send('cue.stop', { cue: await say(context, o.cue), fade: s }) },
    },
    cuetoggle: {
      name: 'Cue: start, or stop if it plays', options: [F.cue(data), fade],
      callback: async ({ options: o }, context) => {
        const cue = await say(context, o.cue)
        if (!F.playOf(data, F.findCue(data, cue))) return send('cue.start', { cue })
        const s = await num(context, o.fade, 'Fade out')
        if (s !== null) send('cue.stop', { cue, fade: s })
      },
    },
    cuepause: { name: 'Cue: pause', options: [F.cue(data), onOff], callback: async ({ options: o }, context) => send('cue.pause', { cue: await say(context, o.cue), on: F.onOff(o.on) }) },
    cuearm: { name: 'Cue: arm or disarm', description: 'A disarmed cue is skipped by GO', options: [F.cue(data), onOff], callback: async ({ options: o }, context) => send('cue.arm', { cue: await say(context, o.cue), on: F.onOff(o.on) }) },

    // ---------- outputs and level ----------
    live: { name: 'Outputs: live on screens', options: [onOff], callback: ({ options: o }) => send('live', { on: F.onOff(o.on) }) },
    test: { name: 'Outputs: test picture', options: [F.output(data), onOff], callback: ({ options: o }) => send('test', { output: Number(o.output), on: F.onOff(o.on) }) },
    master: { name: 'Master level: set', options: [F.text('db', 'Level in dB (-60 to 12, -60 is silent)', '0')], callback: async ({ options: o }, context) => { const db = await num(context, o.db, 'Level'); if (db !== null) send('master', { db }) } },
    masterstep: { name: 'Master level: change', options: [F.number('by', 'Change in dB', 1, -72, 72, { step: 0.5, tooltip: 'Below 0 is quieter' })], callback: ({ options: o }) => send('masterStep', { by: Number(o.by) }) },

    save: plain('Show: save', 'save', {}, 'The show must have been saved once in WL Cue, so that it has a file'),
  }
}

module.exports = { getActions }
