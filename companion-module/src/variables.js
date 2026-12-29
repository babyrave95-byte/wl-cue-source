'use strict'
const F = require('./fields')

const FIXED = {
  standby_number: 'Standby: cue number', standby_name: 'Standby: name', standby_type: 'Standby: type', standby_notes: 'Standby: first line of the notes',
  current_number: 'Current cue: number', current_name: 'Current cue: name', current_left: 'Current cue: time left', current_seconds_left: 'Current cue: seconds left', current_elapsed: 'Current cue: time gone',
  current_length: 'Current cue: length', current_progress: 'Current cue: progress %', current_state: 'Current cue: state',
  longest_left: 'Longest time left', longest_name: 'Longest time left: cue name', playing_count: 'Number of cues playing', playing_names: 'Names of cues playing',
  list_name: 'Cue list: shown', current_list: 'Current cue: cue list',
  live: 'Outputs live on screens', master: 'Master level, dB', error: 'Error that shows in WL Cue',
  show_name: 'Show: name', show_edited: 'Show: has unsaved changes', cue_count: 'Show: number of cues', version: 'WL Cue version',
}
const IDLE = '--:--'

const stateOf = (r) => (!r ? 'Stopped' : r.fading ? 'Fading out' : { waiting: 'Waiting', paused: 'Paused' }[r.state] || 'Running')
const leftOf = (r) => (!r ? IDLE : r.left === undefined ? 'No end' : F.clock(r.left))
/** Cue "1.5 A" -> "cue_1.5_A", since variable names take only some characters. */
const safe = (s) => s.replace(/[^a-zA-Z0-9.-]/g, '_')
const keyOf = (data, cue) => `cue_${safe(cue.number.trim() ? F.refOf(data, cue) : `id${cue.id}`)}`

/** One name per cue. If two numbers become the same name, the first keeps it. */
function keyed(data) {
  const out = new Map()
  for (const c of F.reachable(data)) { const key = keyOf(data, c); if (!out.has(key)) out.set(key, c) }
  return out
}
function keyedLists(data) {
  const out = new Map()
  for (const l of F.listsOf(data)) {
    const key = `list_${safe(l.name.trim())}`
    out.set(out.has(key) ? `list_id${l.id}` : key, l)
  }
  return out
}

function getVariables(data) {
  const out = Object.entries(FIXED).map(([variableId, name]) => ({ variableId, name }))
  for (const [key, c] of keyed(data)) {
    const label = `Cue ${F.refOf(data, c)}`
    out.push({ variableId: `${key}_name`, name: `${label}: name` }, { variableId: `${key}_state`, name: `${label}: state` }, { variableId: `${key}_left`, name: `${label}: time left` })
  }
  for (const [key, l] of keyedLists(data)) {
    const label = `Cue list ${l.name}`
    out.push({ variableId: `${key}_standby`, name: `${label}: standby cue` }, { variableId: `${key}_state`, name: `${label}: state` },
      { variableId: `${key}_current`, name: `${label}: name of the cue playing` }, { variableId: `${key}_left`, name: `${label}: time left` })
  }
  return out
}

/** Values of every variable. Without a connection they are empty, so a button never shows an old time. */
function getValues(data) {
  const { state, show, version } = data
  const out = Object.fromEntries(Object.keys(FIXED).map((k) => [k, '']))
  out.current_left = out.longest_left = IDLE
  if (version) out.version = version
  if (show) Object.assign(out, { show_name: show.name, show_edited: show.dirty ? 'Yes' : 'No', cue_count: show.cues.length })
  if (state) {
    const next = F.cuesOf(data).find((c) => c.id === state.standby)
    if (next) Object.assign(out, { standby_number: next.number, standby_name: next.name, standby_type: next.type, standby_notes: next.notes.split('\n')[0] })
    else out.standby_name = F.cuesOf(data).some((c) => state.list === undefined || c.list === state.list) ? 'End of cue list' : 'No cues'
    const run = F.current(data), cue = F.cueOfRun(data, run)
    out.list_name = F.listsOf(data).find((l) => l.id === state.list)?.name ?? ''
    if (run) Object.assign(out, {
      current_list: F.listName(data, cue),
      current_number: cue?.number ?? '', current_name: cue?.name ?? '', current_left: leftOf(run), current_seconds_left: run.left ?? '', current_elapsed: F.clock(run.elapsed),
      current_length: run.length === undefined ? '' : F.clock(run.length), current_progress: run.progress ?? '', current_state: stateOf(run),
    })
    const longest = state.running.filter((r) => r.left !== undefined).sort((a, b) => b.left - a.left)[0]
    if (longest) Object.assign(out, { longest_left: F.clock(longest.left), longest_name: F.cueOfRun(data, longest)?.name ?? '' })
    Object.assign(out, {
      playing_count: state.running.length, playing_names: state.running.map((r) => F.cueOfRun(data, r)?.name).filter(Boolean).join(', '),
      live: state.live ? 'On' : 'Off', master: state.master.toFixed(1), error: state.error,
    })
  }
  for (const [key, c] of keyed(data)) {
    const run = F.playOf(data, c)
    out[`${key}_name`] = c.name
    out[`${key}_state`] = state ? stateOf(run) : ''
    out[`${key}_left`] = run ? leftOf(run) : ''
  }
  for (const [key, l] of keyedLists(data)) {
    const next = F.standbyOf(data, l), runs = F.runsOf(data, l), run = F.current(data, runs)
    out[`${key}_standby`] = !state ? '' : next ? `${next.number} ${next.name}`.trim() : F.cuesOf(data).some((c) => c.list === l.id) ? 'End of cue list' : 'No cues'
    out[`${key}_state`] = state ? stateOf(run) : ''
    out[`${key}_current`] = F.cueOfRun(data, run)?.name ?? ''
    out[`${key}_left`] = run ? leftOf(run) : ''
  }
  return out
}

module.exports = { getVariables, getValues, keyed, keyedLists }
