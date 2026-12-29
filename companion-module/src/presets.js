'use strict'
const F = require('./fields')
const { keyed, keyedLists } = require('./variables')
const { C } = F

/** Ready-made buttons. `label` is the name of the connection, needed for variables in button texts. */
function getPresets(data, label) {
  const presets = {}
  const v = (id) => `$(${label}:${id})`
  const act = (actionId, options = {}) => ({ actionId, options })
  const fb = (feedbackId, options = {}, style) => ({ feedbackId, options, ...(style ? { style } : {}) })
  const lit = (bgcolor, color = C.white) => ({ bgcolor, color })
  const RUNNING = lit(C.green), NEXT = lit(C.standby, C.black), STOP = lit(C.red)

  function add(id, category, name, text, down, more = {}) {
    const { feedbacks = [], size = '14', color = C.text, bgcolor = C.back, left, right } = more
    presets[id] = {
      type: 'button', category, name,
      style: { text, size, color, bgcolor, show_topbar: false },
      options: { relativeDelay: false, stepAutoProgress: true, rotaryActions: !!left },
      steps: [{ down: down ? [down] : [], up: [], ...(left ? { rotate_left: [left], rotate_right: [right] } : {}) }],
      feedbacks,
    }
  }
  const heading = (id, category, name, text) => { presets[id] = { type: 'text', category, name, text } }

  heading('g_h', 'Show', 'Run the show', '')
  add('g_go', 'Show', 'GO', 'GO', act('go'), { size: '30', bgcolor: C.go, color: C.white, feedbacks: [fb('endoflist', {}, { color: C.dim })] })
  add('g_gonext', 'Show', 'GO, with the standby cue', `GO\\n${v('standby_number')} ${v('standby_name')}`, act('go'), { bgcolor: C.go, color: C.white, feedbacks: [fb('endoflist', {}, { color: C.dim })] })
  add('g_stop', 'Show', 'Stop all with a fade. Press twice to stop at once', 'Stop\\nall', act('stopall'), { size: '18', bgcolor: C.red, color: C.white })
  add('g_stopnow', 'Show', 'Stop all at once', 'Stop\\nnow', act('stopnow'), { size: '18', bgcolor: C.red, color: C.white })
  add('g_pause', 'Show', 'Pause or continue everything', 'Pause\\nall', act('pauseall', { on: 'toggle' }), { size: '18', feedbacks: [fb('anypaused', {}, NEXT)] })

  heading('s_h', 'Show', 'Standby', 'The cue that GO starts next. Turn a dial to move it.')
  add('s_show', 'Show', 'Standby cue. Dial: move up or down', `Standby\\n${v('standby_number')} ${v('standby_name')}`, null, { color: C.standby, left: act('standbymove', { by: -1 }), right: act('standbymove', { by: 1 }) })
  add('s_notes', 'Show', 'Notes for the standby cue', v('standby_notes'), null, { size: 'auto', color: C.standby })
  add('s_up', 'Show', 'Standby up', 'Standby\\nup', act('standbymove', { by: -1 }))
  add('s_down', 'Show', 'Standby down', 'Standby\\ndown', act('standbymove', { by: 1 }))
  add('s_first', 'Show', 'Standby to the first cue', 'Standby\\nfirst cue', act('standbyfirst'))

  const lists = [...keyedLists(data)]
  heading('q_h', 'Cue lists', 'Cue lists', lists.length ? 'Each list has its own standby. GO on a list starts its next cue without showing the list.' : 'Connect to WL Cue 0.5.1 or later to get buttons for each cue list.')
  add('q_shown', 'Cue lists', 'The list that is shown. Dial: change list', `List\\n${v('list_name')}`, null, { left: act('listmove', { by: -1 }), right: act('listmove', { by: 1 }) })
  add('q_prev', 'Cue lists', 'Show the previous list', 'Previous\\nlist', act('listmove', { by: -1 }))
  add('q_next', 'Cue lists', 'Show the next list', 'Next\\nlist', act('listmove', { by: 1 }))
  for (const [key, l] of lists) {
    const ref = F.listRef(data, l), o = { list: ref }, name = l.name
    const playing = fb('liststate', { ...o, state: 'playing' }, RUNNING), paused = fb('liststate', { ...o, state: 'paused' }, NEXT)
    heading(`q_h_${key}`, 'Cue lists', name, '')
    add(`q_show_${key}`, 'Cue lists', `Show ${name}`, name, act('listshow', o), { feedbacks: [fb('listshown', o, lit(C.blue))] })
    add(`q_go_${key}`, 'Cue lists', `GO in ${name}`, `GO ${name}\\n${v(`${key}_standby`)}`, act('listgo', o), { bgcolor: C.go, color: C.white, feedbacks: [fb('listend', o, { color: C.dim })] })
    add(`q_time_${key}`, 'Cue lists', `What plays in ${name}, and time left. Press to pause`, `${name}\\n${v(`${key}_current`)}\\n${v(`${key}_left`)}`, act('listpause', { ...o, on: 'toggle' }), { feedbacks: [playing, paused, fb('listbar', o)] })
    add(`q_stop_${key}`, 'Cue lists', `Fade out ${name} in one second`, `Stop\\n${name}`, act('liststop', { ...o, fade: '1' }), { bgcolor: C.red, color: C.white })
  }

  const time = [fb('timebar'), fb('anyplaying', {}, { color: C.white }), fb('timebelow', { seconds: 10 }, NEXT)]
  heading('t_h', 'Time', 'Time left', 'Follows the latest started cue that has an end. Turns amber for the last 10 seconds.')
  add('t_left', 'Time', 'Time left', v('current_left'), null, { size: '24', color: C.dim, feedbacks: time })
  add('t_name', 'Time', 'Name and time left', `${v('current_name')}\\n${v('current_left')}`, null, { color: C.dim, feedbacks: time })
  add('t_gone', 'Time', 'Time gone and length', `${v('current_elapsed')}\\n${v('current_length')}`, null, { size: '18', feedbacks: [fb('timebar')] })
  add('t_longest', 'Time', 'Longest time left of all cues', `Longest\\n${v('longest_name')}\\n${v('longest_left')}`, null)
  add('t_playing', 'Time', 'What plays now', `Playing ${v('playing_count')}\\n${v('playing_names')}`, null, { size: 'auto', feedbacks: [fb('anyplaying', {}, RUNNING)] })

  const cues = [...keyed(data)].slice(0, 200)
  const cueButtons = (cat, prefix, title, info, make) => {
    heading(`${prefix}_h`, cat, title, cues.length ? info : 'Connect to WL Cue to get one button for each cue.')
    let list
    for (const [key, c] of cues) {
      if (F.several(data) && c.list !== list) { list = c.list; heading(`${prefix}_h_${list}`, cat, F.listName(data, c), '') }
      make(`${prefix}_${key}`, cat, F.refOf(data, c), c, key)
    }
  }
  const looks = (cue) => [fb('cuecolour', { cue }), fb('cuedisarmed', { cue }, { color: C.dim }), fb('cuestandby', { cue }, { color: C.standby }), fb('cuestate', { cue, state: 'playing' }, RUNNING), fb('cuestate', { cue, state: 'paused' }, NEXT), fb('cuebar', { cue })]
  cueButtons('Cues: start', 'c', 'Start one cue', 'Press to start, press again to fade out in one second. Standby does not move. The buttons follow the cue number.', (id, cat, cue, c, key) =>
    add(id, cat, `Start or stop ${cue} ${c.name}`, `${c.number}\\n${v(`${key}_name`)}\\n${v(`${key}_left`)}`, act('cuetoggle', { cue, fade: '1' }), { feedbacks: looks(cue) }))
  cueButtons('Cues: standby', 'n', 'Choose standby', 'Press to make the cue the next one for GO.', (id, cat, cue, c, key) =>
    add(id, cat, `Standby ${cue} ${c.name}`, `Standby\\n${c.number}\\n${v(`${key}_name`)}`, act('standbyset', { cue }), { feedbacks: [fb('cuestandby', { cue }, NEXT)] }))

  heading('o_h', 'Outputs and level', 'Outputs', '')
  add('o_live', 'Outputs and level', 'Outputs live on screens, on or off', `Live\\n${v('live')}`, act('live', { on: 'toggle' }), { size: '18', feedbacks: [fb('live', {}, STOP)] })
  ;(data.show?.outputs || [{ name: 'Output 1' }]).forEach((o, i) => add(`o_test${i + 1}`, 'Outputs and level', `Test picture on ${o.name}`, `Test\\n${o.name}`, act('test', { output: i + 1, on: 'toggle' }), { feedbacks: [fb('test', { output: i + 1 }, NEXT)] }))
  const level = [fb('masterlevel', { db: 0 }, { color: C.standby })]
  heading('l_h', 'Outputs and level', 'Master level', 'Amber when it is not 0 dB.')
  add('l_dial', 'Outputs and level', 'Level. Press: 0 dB. Dial: louder or quieter', `Master\\n${v('master')} dB`, act('master', { db: '0' }), { feedbacks: level, left: act('masterstep', { by: -1 }), right: act('masterstep', { by: 1 }) })
  add('l_up', 'Outputs and level', 'Louder', 'Master\\n+1 dB', act('masterstep', { by: 1 }))
  add('l_down', 'Outputs and level', 'Quieter', 'Master\\n-1 dB', act('masterstep', { by: -1 }))

  heading('w_h', 'WL Cue', 'Show and program', '')
  add('w_connection', 'WL Cue', 'Connection', 'WL Cue', null, { bgcolor: C.red, feedbacks: [fb('connected', {}, RUNNING)] })
  add('w_show', 'WL Cue', 'Show name and number of cues', `${v('show_name')}\\n${v('cue_count')} cues`, null, { feedbacks: [fb('edited', {}, { color: C.standby })] })
  add('w_save', 'WL Cue', 'Save show', 'Save\\nshow', act('save'), { size: '18', feedbacks: [fb('edited', {}, NEXT)] })
  add('w_error', 'WL Cue', 'Error in WL Cue', `Error\\n${v('error')}`, null, { color: C.dim, feedbacks: [fb('error', {}, STOP)] })
  add('w_signal', 'WL Cue', 'NDI signal lost', 'NDI\\nsignal', null, { color: C.dim, feedbacks: [fb('nosignal', {}, STOP)] })
  return presets
}

module.exports = { getPresets }
