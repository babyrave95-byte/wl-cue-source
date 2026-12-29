'use strict'
// Checks the module without Companion and without WL Cue. The real program is tried in app.test.js.
const test = require('node:test')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const path = require('node:path')
const { getActions } = require('../src/actions')
const { getFeedbacks, USES } = require('../src/feedbacks')
const { getVariables, getValues } = require('../src/variables')
const { getPresets } = require('../src/presets')
const { clock } = require('../src/fields')

const cue = (id, number, name, type, extra = {}) => ({ id, number, name, type, depth: 0, armed: true, notes: '', color: '', ...extra })
const world = () => ({
  version: '0.2.0',
  show: {
    name: 'Test', saved: true, dirty: false, outputs: [{ name: 'Stage', test: false }, { name: 'Side', test: true }],
    cues: [cue(1, '', 'Welcome', 'Memo'), cue(2, '1', 'Intro', 'Video', { color: '#ff0000' }), cue(3, '2', 'Loop', 'Audio', { notes: 'First\nSecond' }), cue(4, '', 'No number', 'Text'),
      cue(5, '1', 'Same number', 'Text'), cue(6, '3.5 A', 'Off', 'Image', { armed: false }), cue(7, '3.5_A', 'Same variable', 'Fade')],
  },
  state: {
    standby: 3, live: false, master: -3, error: '',
    running: [{ serial: 1, cue: 2, state: 'running', elapsed: 5, length: 70, left: 65, progress: 7, fading: false, signal: true }, { serial: 2, cue: 4, state: 'paused', elapsed: 3, fading: false, signal: true }],
  },
})
const context = { parseVariablesInString: async (s) => s }
const defaults = (def) => Object.fromEntries(def.options.map((o) => [o.id, o.default]))
const actionsFor = (data) => {
  const calls = [], warnings = []
  return { calls, warnings, actions: getActions({ data, send: (cmd, args) => calls.push([cmd, args]), warn: (t) => warnings.push(t) }) }
}
const feedbacksFor = (data) => getFeedbacks({ data, isConnected: () => true })

test('every action sends a command that WL Cue knows, and every command has an action', async () => {
  const source = fs.readFileSync(path.join(__dirname, '../../src/control/remote.cpp'), 'utf8')
  const known = new Set([...source.matchAll(/cmd == "([\w.]+)"/g)].map((m) => m[1]))
  const { calls, warnings, actions } = actionsFor(world())
  for (const [id, a] of Object.entries(actions)) {
    const before = calls.length
    await a.callback({ options: defaults(a) }, context)
    assert.ok(calls.length > before, `${id} did nothing`)
  }
  assert.deepEqual(warnings, [])
  assert.deepEqual([...new Set(calls.map((c) => c[0]))].filter((c) => !known.has(c)), [])
  assert.deepEqual([...known].filter((c) => !calls.some((x) => x[0] === c) && c !== 'cue.start'), [])
})

test('start or stop depends on whether the cue plays, and a bad number sends nothing', async () => {
  const { calls, warnings, actions } = actionsFor(world())
  await actions.cuetoggle.callback({ options: { cue: '1', fade: '1,5' } }, context)
  await actions.cuetoggle.callback({ options: { cue: '2', fade: '1' } }, context)
  await actions.master.callback({ options: { db: 'loud' } }, context)
  assert.deepEqual(calls, [['cue.stop', { cue: '1', fade: 1.5 }], ['cue.start', { cue: '2' }]])
  assert.equal(warnings.length, 1)
})

test('every ready-made button uses actions, options, feedbacks and variables that exist', async () => {
  for (const data of [world(), twoLists(), { state: null, show: null, version: '' }]) {
    const { actions } = actionsFor(data), feedbacks = feedbacksFor(data)
    const known = new Set(getVariables(data).map((v) => v.variableId))
    for (const [id, p] of Object.entries(getPresets(data, 'wl'))) {
      if (p.type === 'text') continue
      for (const [, name] of p.style.text.matchAll(/\$\(wl:([^)]+)\)/g)) assert.ok(known.has(name), `${id}: ${name}`)
      for (const f of p.feedbacks) {
        assert.ok(feedbacks[f.feedbackId], `${id}: ${f.feedbackId}`)
        // Without a style of its own the button turns black in Companion
        if (feedbacks[f.feedbackId].type === 'boolean') assert.ok(Object.keys(f.style || {}).length, `${id}: ${f.feedbackId} has no style`)
        assert.deepEqual(Object.keys(f.options).sort(), Object.keys(defaults(feedbacks[f.feedbackId])).sort(), `${id}: ${f.feedbackId}`)
        await feedbacks[f.feedbackId].callback({ options: f.options, image: { width: 72, height: 72 } }, context)
      }
      const s = p.steps[0]
      for (const a of [...s.down, ...(s.rotate_left || []), ...(s.rotate_right || [])]) {
        assert.ok(actions[a.actionId], `${id}: ${a.actionId}`)
        assert.deepEqual(Object.keys(a.options).sort(), Object.keys(defaults(actions[a.actionId])).sort(), `${id}: ${a.actionId}`)
      }
    }
  }
})

test('feedbacks follow the state, and are listed under what they depend on', async () => {
  const data = world()
  const is = (id, options) => feedbacksFor(data)[id].callback({ options, image: { width: 72, height: 58 } }, context)
  const listed = new Set(Object.values(USES).flat())
  assert.deepEqual(Object.keys(feedbacksFor(data)).filter((f) => !listed.has(f)), ['connected'])
  for (const f of listed) assert.ok(feedbacksFor(data)[f], f)
  assert.deepEqual(await Promise.all(['playing', 'running', 'paused', 'stopped'].map((state) => is('cuestate', { cue: '1', state }))), [true, true, false, false])
  assert.equal(await is('cuestate', { cue: '#4', state: 'paused' }), true)
  assert.equal(await is('cuestate', { cue: '99', state: 'stopped' }), false)
  assert.equal(await is('cuestandby', { cue: '2' }), true)
  assert.equal(await is('cuedisarmed', { cue: '3.5 A' }), true)
  assert.deepEqual(await is('cuecolour', { cue: '1' }), { color: 0xff0000 })
  assert.deepEqual([await is('timebelow', { seconds: 65 }), await is('timebelow', { seconds: 64 })], [true, false])
  assert.deepEqual([await is('test', { output: 1 }), await is('test', { output: 2 })], [false, true])
  assert.deepEqual([await is('masterlevel', { db: 0 }), await is('masterlevel', { db: -3 })], [true, false])
  const bar = await is('timebar', {})
  assert.equal(Buffer.from(bar.imageBuffer, 'base64').length, bar.imageBufferPosition.width * bar.imageBufferPosition.height * 4)
  data.state = null
  assert.equal(await is('cuestate', { cue: '1', state: 'stopped' }), false)
})

const twoLists = () => {
  const data = world()
  data.show.lists = [{ id: 20, name: 'Main list' }, { id: 21, name: 'Walk-in' }, { id: 22, name: 'Walk-in' }]
  for (const c of data.show.cues) c.list = 20
  data.show.cues.push(cue(8, '1', 'Song', 'Audio', { list: 21 }), cue(9, '7', 'Loop', 'Audio', { list: 21 }))
  data.state.list = 21
  data.state.lists = [{ id: 20, standby: 3 }, { id: 21, standby: 0 }, { id: 22, standby: 0 }]
  data.state.running = [{ serial: 1, cue: 8, state: 'running', elapsed: 5, length: 70, left: 65, progress: 7, fading: false, signal: true }]
  return data
}

test('cue lists: each has its own cues, standby and state', async () => {
  const data = twoLists(), { calls, warnings, actions } = actionsFor(data)
  const is = (id, options) => feedbacksFor(data)[id].callback({ options, image: { width: 72, height: 58 } }, context)
  // The same number in two lists: the list name goes first. A number that only one list has stands alone.
  const refs = actions.cuestart.options[0].choices.map((c) => c.id)
  assert.ok(refs.includes('1') && refs.includes('Walk-in/1') && refs.includes('7'))
  assert.deepEqual([await is('cuestate', { cue: '1', state: 'playing' }), await is('cuestate', { cue: 'Walk-in/1', state: 'playing' })], [false, true])
  assert.deepEqual(actions.listgo.options[0].choices.map((c) => c.id), ['Main list', 'Walk-in', '#22'])
  assert.deepEqual([await is('listshown', { list: 'Walk-in' }), await is('listshown', { list: '1' }), await is('listshown', { list: '#22' })], [true, false, false])
  assert.deepEqual([await is('liststate', { list: 'Walk-in', state: 'playing' }), await is('liststate', { list: 'Main list', state: 'stopped' }), await is('liststate', { list: 'x', state: 'stopped' })], [true, true, false])
  assert.deepEqual([await is('listend', { list: 'Main list' }), await is('listend', { list: 'Walk-in' })], [false, true])
  const v = getValues(data)
  assert.deepEqual(getVariables(data).map((x) => x.variableId).sort(), Object.keys(v).sort())
  assert.deepEqual([v.list_name, v.current_list, v['list_Walk-in_current'], v['list_Walk-in_left'], v['list_Walk-in_standby'], v.list_id22_standby, v.list_Main_list_standby, v.list_Main_list_state], ['Walk-in', 'Walk-in', 'Song', '1:05', 'End of cue list', 'No cues', '2 Loop', 'Stopped'])
  assert.deepEqual([v.cue_1_name, v['cue_Walk-in_1_name'], v['cue_Walk-in_1_left']], ['Intro', 'Song', '1:05'])
  for (const id of Object.keys(v)) assert.match(id, /^[a-zA-Z0-9_.-]+$/)
  await actions.liststop.callback({ options: { list: 'Walk-in', fade: '1,5' } }, context)
  assert.deepEqual([calls, warnings], [[['list.stop', { list: 'Walk-in', fade: 1.5 }]], []])
})

test('variables: every one has a value, and none looks live without a connection', () => {
  const data = world(), values = getValues(data)
  assert.deepEqual(getVariables(data).map((v) => v.variableId).sort(), Object.keys(values).sort())
  assert.deepEqual([values.current_name, values.current_left, values.current_state], ['Intro', '1:05', 'Running'])
  assert.deepEqual([values.standby_name, values.standby_notes, values.master], ['Loop', 'First', '-3.0'])
  assert.deepEqual([values.cue_1_name, values.cue_1_left, values.cue_id4_state, values.cue_id4_left, values.cue_2_state], ['Intro', '1:05', 'Paused', 'No end', 'Stopped'])
  assert.equal(values['cue_3.5_A_name'], 'Off')
  for (const id of Object.keys(values)) assert.match(id, /^[a-zA-Z0-9_.-]+$/)
  const gone = getValues({ state: null, show: null, version: '' })
  assert.deepEqual([gone.current_left, gone.standby_name, gone.live], ['--:--', '', ''])
  data.state.standby = 0
  assert.equal(getValues(data).standby_name, 'End of cue list')
  assert.deepEqual([65, 3700, 0].map(clock), ['1:05', '1:01:40', '0:00'])
})
