'use strict'
// Lists, option fields and look-ups shared by actions, feedbacks, variables and buttons.

const rgb = (hex) => parseInt(hex.slice(1), 16)
// The colours of WL Cue itself: teal GO, amber standby, red stop.
const C = {
  back: rgb('#13151a'), text: rgb('#e8ecf2'), dim: rgb('#8d96a3'), white: rgb('#ffffff'), black: rgb('#000000'),
  go: rgb('#1c736b'), green: rgb('#138a5e'), standby: rgb('#fab338'), red: rgb('#a32a24'), blue: rgb('#1f4f8f'), track: rgb('#2b303a'),
}

const pad = (n) => String(n).padStart(2, '0')
/** 90 -> "1:30", 3700 -> "1:01:40", the same way as in WL Cue */
function clock(seconds) {
  const s = Math.max(0, Math.trunc(seconds)), h = Math.floor(s / 3600)
  return h ? `${h}:${pad(Math.floor(s / 60) % 60)}:${pad(s % 60)}` : `${Math.floor(s / 60)}:${pad(s % 60)}`
}

const list = (pairs) => pairs.map(([id, label]) => ({ id, label }))
const dropdown = (id, label, choices, value = choices[0]?.id, extra = {}) => ({ type: 'dropdown', id, label, choices, default: value, ...extra })
const number = (id, label, value, min, max, extra = {}) => ({ type: 'number', id, label, default: value, min, max, ...extra })
const text = (id, label, value = '', extra = {}) => ({ type: 'textinput', id, label, default: value, useVariables: true, ...extra })

const ON_OFF = list([['toggle', 'Toggle'], ['on', 'On'], ['off', 'Off']])
const onOff = (v) => ({ on: true, off: false })[v] ?? 'toggle'

/** What a button stores for a cue: its number, or "#id" for a cue without a number. */
const refOf = (cue) => cue.number.trim() || `#${cue.id}`
const cuesOf = (data) => data.show?.cues || []
/** The first cue with that number, as WL Cue itself picks it. */
const findCue = (data, ref) => {
  const s = String(ref ?? '').trim()
  return s ? cuesOf(data).find((c) => (s[0] === '#' ? `#${c.id}` === s : c.number.trim() === s)) : undefined
}
/** Cues that a button can point to. When several share a number only the first can be reached. */
const reachable = (data) => cuesOf(data).filter((c) => c.type !== 'Memo' && findCue(data, refOf(c)) === c)
const cueChoices = (data) => reachable(data).map((c) => ({ id: refOf(c), label: `${'   '.repeat(c.depth)}${c.number ? `${c.number}. ` : ''}${c.name} (${c.type})` }))
const cue = (data) => {
  const choices = cueChoices(data)
  return dropdown('cue', 'Cue', choices.length ? choices : [{ id: '1', label: '1' }], choices[0]?.id ?? '1', { allowCustom: true, tooltip: 'Choose a cue, or type its number or a variable' })
}
const output = (data) => {
  const outs = data.show?.outputs || []
  return dropdown('output', 'Output', outs.length ? outs.map((o, i) => ({ id: i + 1, label: `${i + 1}. ${o.name}` })) : [{ id: 1, label: '1' }], 1)
}

/** The latest start of a cue that is still playing. */
const playOf = (data, c) => (c && data.state ? data.state.running.filter((r) => r.cue === c.id).at(-1) : undefined)

const MEDIA = ['Audio', 'Video', 'Image', 'Text', 'NDI']
/** The cue to show time for: the latest started media with an end, then other media, then anything else. */
function current(data) {
  const runs = data.state?.running || []
  const type = (r) => cuesOf(data).find((c) => c.id === r.cue)?.type
  const media = runs.filter((r) => MEDIA.includes(type(r)))
  return media.filter((r) => r.left !== undefined && r.state !== 'waiting').at(-1) || media.at(-1) || runs.at(-1)
}
const cueOfRun = (data, run) => (run ? cuesOf(data).find((c) => c.id === run.cue) : undefined)

module.exports = { rgb, C, clock, list, dropdown, number, text, ON_OFF, onOff, refOf, cuesOf, findCue, reachable, cueChoices, cue, output, playOf, current, cueOfRun }
