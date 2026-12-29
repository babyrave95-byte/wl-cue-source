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

const cuesOf = (data) => data.show?.cues || []
/** The cue lists. Empty before WL Cue 0.5.1, which did not tell. */
const listsOf = (data) => data.show?.lists || []
const several = (data) => listsOf(data).length > 1
const listName = (data, c) => listsOf(data).find((l) => l.id === c?.list)?.name ?? ''
/** The first cue with that number, as WL Cue itself picks it. "Walk-in/3" is cue 3 in the list Walk-in. */
const findCue = (data, ref) => {
  const s = String(ref ?? '').trim()
  if (!s) return undefined
  const found = cuesOf(data).find((c) => (s[0] === '#' ? `#${c.id}` === s : c.number.trim() === s))
  if (found) return found
  for (const l of listsOf(data)) {
    const start = `${l.name.trim()}/`
    const c = s.length > start.length && s.startsWith(start) && cuesOf(data).find((x) => x.list === l.id && x.number.trim() === s.slice(start.length))
    if (c) return c
  }
  return undefined
}
/** What a button stores for a cue: its number, "list/number" when another list has that number too, or "#id" without a number.
 *  Undefined when an earlier cue in the same list has the number, since then only that one can be reached. */
const refOf = (data, cue) => {
  const n = cue.number.trim()
  return (n ? [n, `${listName(data, cue).trim()}/${n}`] : [`#${cue.id}`]).find((ref) => findCue(data, ref) === cue)
}
/** Cues that a button can point to. */
const reachable = (data) => cuesOf(data).filter((c) => c.type !== 'Memo' && refOf(data, c))
const cueChoices = (data) => reachable(data).map((c) => ({ id: refOf(data, c), label: `${several(data) ? `${listName(data, c)}: ` : ''}${'   '.repeat(c.depth)}${c.number ? `${c.number}. ` : ''}${c.name} (${c.type})` }))

/** A list by name, "#id", or place among the tabs, as WL Cue itself picks it. */
const findList = (data, ref) => {
  const s = String(ref ?? '').trim(), lists = listsOf(data)
  return s ? lists.find((l) => (s[0] === '#' ? `#${l.id}` === s : l.name.trim() === s)) || lists.find((_, i) => String(i + 1) === s) : undefined
}
const listRef = (data, l) => (findList(data, l.name) === l ? l.name.trim() : `#${l.id}`)
const cueList = (data) => {
  const choices = listsOf(data).map((l) => ({ id: listRef(data, l), label: l.name }))
  return dropdown('list', 'Cue list', choices.length ? choices : [{ id: '1', label: '1' }], choices[0]?.id ?? '1', { allowCustom: true, tooltip: 'Choose a list, or type its name, its place among the tabs (1 is the first) or a variable. Needs WL Cue 0.5.1 or later' })
}
/** The cue standing by in a list. */
const standbyOf = (data, l) => { const id = data.state?.lists?.find((x) => x.id === l?.id)?.standby; return id ? cuesOf(data).find((c) => c.id === id) : undefined }
const runsOf = (data, l) => (l && data.state ? data.state.running.filter((r) => cueOfRun(data, r)?.list === l.id) : [])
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
function current(data, runs = data.state?.running || []) {
  const type = (r) => cuesOf(data).find((c) => c.id === r.cue)?.type
  const media = runs.filter((r) => MEDIA.includes(type(r)))
  return media.filter((r) => r.left !== undefined && r.state !== 'waiting').at(-1) || media.at(-1) || runs.at(-1)
}
const cueOfRun = (data, run) => (run ? cuesOf(data).find((c) => c.id === run.cue) : undefined)

module.exports = { rgb, C, clock, list, dropdown, number, text, ON_OFF, onOff, refOf, cuesOf, listsOf, several, listName, findList, listRef, cueList, standbyOf, runsOf, findCue, reachable, cueChoices, cue, output, playOf, current, cueOfRun }
