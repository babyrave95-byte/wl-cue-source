'use strict'
// Starts the real WL Cue and controls it with the real link and actions of this module.
//   WLCUE_APP="<path to the WL Cue program>" node --test test/app.test.js
// Skipped without WLCUE_APP. Needs a display (xvfb-run on Linux) and works without a sound card (SDL_AUDIODRIVER=dummy).
const test = require('node:test')
const assert = require('node:assert/strict')
const { spawn } = require('node:child_process')
const fs = require('node:fs')
const net = require('node:net')
const os = require('node:os')
const path = require('node:path')
const { Link } = require('../src/link')
const { getActions } = require('../src/actions')
const { getValues } = require('../src/variables')

const PORT = 4973
const sleep = (ms) => new Promise((r) => setTimeout(r, ms))
async function until(what, check, ms = 5000) {
  const end = Date.now() + ms
  while (!check()) {
    if (Date.now() > end) assert.fail(`Never happened: ${what}`)
    await sleep(20)
  }
}

/** Silent stereo WAV, 48 kHz. */
function wav(seconds) {
  const size = seconds * 48000 * 4, b = Buffer.alloc(44 + size)
  b.write('RIFF'); b.writeUInt32LE(36 + size, 4); b.write('WAVEfmt ', 8); b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(2, 22)
  b.writeUInt32LE(48000, 24); b.writeUInt32LE(192000, 28); b.writeUInt16LE(4, 32); b.writeUInt16LE(16, 34); b.write('data', 36); b.writeUInt32LE(size, 40)
  return b
}

/** The program with a show, and a link to it. */
function start(t, file) {
  const app = spawn(process.env.WLCUE_APP, [file, '--control-port', String(PORT)], { stdio: 'inherit' })
  let exit = null
  app.on('exit', (code, signal) => { exit = code ?? signal })
  const data = { state: null, show: null, version: '' }, refused = [], reasons = []
  const link = new Link('127.0.0.1', PORT)
  link.on('up', (hello) => { data.version = hello.version })
  link.on('topic', (type, value) => { data[type] = value })
  link.on('refused', (e) => refused.push(e))
  link.on('down', (r) => reasons.push(r))
  t.after(() => { link.close(); app.kill('SIGKILL') })

  const press = (id, options = {}) => {
    const action = getActions({ data, send: (c, a) => assert.ok(link.send(c, a)), warn: assert.fail })[id]
    return action.callback({ options: { ...Object.fromEntries(action.options.map((o) => [o.id, o.default])), ...options } }, { parseVariablesInString: async (s) => s })
  }
  const run = (id) => data.state.running.find((r) => r.cue === id)
  return { app, link, data, refused, reasons, press, run, ended: () => exit }
}

test('the real WL Cue', { skip: !process.env.WLCUE_APP && 'WLCUE_APP is not set', timeout: 90000 }, async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'wlcue-åäö-'))
  const file = path.join(dir, 'Föreställning.wlcue')
  fs.writeFileSync(path.join(dir, 'ton.wav'), wav(20))
  fs.writeFileSync(file, JSON.stringify({
    format: 'wlcue', version: 1, outputs: [{ name: 'Stage', display: -1, width: 320, height: 180 }], settings: { panic_fade: 1 },
    cues: [
      { id: 1, type: 'audio', number: '1', name: 'Åska', file: 'ton.wav', notes: 'Först' },
      { id: 2, type: 'text', number: '2', name: 'Titel', text: 'Hej', duration: 0 },
      { id: 3, type: 'group', number: '3', name: 'Grupp', children: [{ id: 4, type: 'text', number: '3.1', name: 'Inuti', text: 'A' }, { id: 5, type: 'audio', number: '3.2', name: 'Ljud', file: 'ton.wav', level_db: -10 }] },
      { id: 6, type: 'text', number: '4', name: 'Sen', text: 'B', pre_wait: 30 },
    ],
  }))
  const { app, link, data, refused, reasons, press, run, ended } = start(t, file)

  await until('connected, with the show', () => data.state && data.show, 40000)
  assert.match(data.version, /^\d+\.\d+\.\d+$/)
  assert.equal(data.show.name, 'Föreställning')
  assert.deepEqual(data.show.cues.map((c) => [c.number, c.name, c.type, c.depth]), [['1', 'Åska', 'Audio', 0], ['2', 'Titel', 'Text', 0], ['3', 'Grupp', 'Group', 0], ['3.1', 'Inuti', 'Text', 1], ['3.2', 'Ljud', 'Audio', 1], ['4', 'Sen', 'Text', 0]])
  assert.equal(data.state.standby, 1)

  // GO, time left and pause
  await press('go')
  await until('cue 1 runs and standby moved', () => run(1)?.state === 'running' && data.state.standby === 2)
  assert.equal(run(1).length, 20)
  await until('time passes', () => run(1).left <= 18)
  assert.match(getValues(data).current_left, /^0:1\d$/)
  await press('cuepause', { cue: '1' })
  await until('cue 1 paused', () => run(1).state === 'paused')
  const left = run(1).left
  await sleep(1300)
  assert.equal(run(1).left, left)
  await press('pauseall', { on: 'off' })
  await until('cue 1 continues', () => run(1).state === 'running')

  // Standby
  await press('standbymove', { by: 1 })
  await until('standby on 3', () => data.state.standby === 3)
  await press('standbyset', { cue: '4' })
  await until('standby on 4', () => data.state.standby === 6)
  await press('go')
  await until('cue 4 waits', () => run(6)?.state === 'waiting' && data.state.standby === 0)
  assert.equal(getValues(data).standby_name, 'End of cue list')
  await press('go')
  await until('GO at the end is refused', () => refused.length === 1)
  await press('standbyfirst')
  await until('standby on 1', () => data.state.standby === 1)

  // A group: start, pause and stop reach what is inside it
  await press('cuetoggle', { cue: '3' })
  await until('group runs', () => run(3) && run(4) && run(5))
  await press('cuepause', { cue: '3', on: 'on' })
  await until('group paused, cue 1 not', () => [3, 4, 5].every((id) => run(id).state === 'paused') && run(1).state === 'running')
  await press('cuetoggle', { cue: '3', fade: '0' })
  await until('group stopped, cue 1 not', () => ![3, 4, 5].some(run) && run(1))

  // Stop with a fade, then at once
  await press('stopall')
  await until('cue 1 fades', () => run(1)?.fading)
  await press('stopall')
  await until('everything stopped at once', () => !data.state.running.length, 700)

  // Outputs, level, arm and save
  await press('live')
  await until('live', () => data.state.live)
  await press('live', { on: 'off' })
  await until('not live', () => !data.state.live)
  await press('test', { output: 1 })
  await until('test picture', () => data.show.outputs[0].test)
  await press('master', { db: '-6' })
  await press('masterstep', { by: -1.5 })
  await until('level and unsaved', () => data.state.master === -7.5 && data.show.dirty)
  await press('cuearm', { cue: '2' })
  await until('disarmed', () => !data.show.cues[1].armed)
  await press('cuestart', { cue: '2' })
  await until('a disarmed cue is refused', () => refused.length === 2)
  await press('save')
  await until('saved', () => !data.show.dirty)
  const saved = JSON.parse(fs.readFileSync(file, 'utf8'))
  assert.deepEqual([saved.settings.master_db, saved.cues[1].armed, saved.cues[0].file], [-7.5, false, 'ton.wav'])

  // Bad input: refused or cut off, and the program goes on
  link.send('cue.start', { cue: 'finns inte' })
  link.send('master', { db: 'x' })
  link.send('test', { output: 1e300, on: true })
  link.send('test', { output: 0.5, on: true })
  link.send('nonsense')
  await until('bad commands refused', () => refused.length === 7)
  for (const text of ['GET / HTTP/1.1\r\nHost: x\r\n\r\n', '[1]\n', 'x'.repeat(300000)]) {
    await new Promise((resolve, reject) => {
      const s = net.connect(PORT, '127.0.0.1', () => s.write(text))
      s.on('error', () => {})
      s.on('close', resolve)
      s.resume()
      setTimeout(() => reject(new Error(`Not cut off: ${text.slice(0, 10)}`)), 4000).unref()
    })
  }
  // Several at once, and a client that comes later gets everything
  const more = [...Array(5)].map(() => new Link('127.0.0.1', PORT)), got = more.map(() => new Set())
  more.forEach((l, i) => l.on('topic', (type) => got[i].add(type)))
  await until('all got the show', () => got.every((g) => g.has('show') && g.has('state')))
  more.forEach((l) => l.close())

  assert.deepEqual([ended(), reasons.filter((r) => !/not running/.test(r))], [null, []])
  app.kill('SIGKILL')
  await until('lost connection is noticed', () => !link.connected)
})

test('several cue lists', { skip: !process.env.WLCUE_APP && 'WLCUE_APP is not set', timeout: 90000 }, async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'wlcue-lists-'))
  const file = path.join(dir, 'Lists.wlcue')
  fs.writeFileSync(path.join(dir, 'ton.wav'), wav(20))
  const sound = (id, number, name) => ({ id, type: 'audio', number, name, file: 'ton.wav', join: 'together' })
  fs.writeFileSync(file, JSON.stringify({
    format: 'wlcue', version: 2, outputs: [{ name: 'Stage', display: -1, width: 320, height: 180 }], settings: { crossfade: false },
    lists: [{ id: 50, name: 'Main list', cues: [sound(1, '1', 'A'), sound(2, '2', 'B')] }, { id: 51, name: 'Insläpp', cues: [sound(3, '1', 'C'), sound(4, '2', 'D')] }, { id: 52, name: 'Tom', cues: [] }],
  }))
  const { data, refused, press, run, link, ended } = start(t, file)
  const standby = (id) => data.state.lists.find((l) => l.id === id).standby
  await until('connected, with the show', () => data.state && data.show, 40000)
  assert.deepEqual(data.show.lists, [{ id: 50, name: 'Main list' }, { id: 51, name: 'Insläpp' }, { id: 52, name: 'Tom' }])
  assert.deepEqual(data.show.cues.map((c) => c.list), [50, 50, 51, 51])
  assert.deepEqual([data.state.list, standby(50), standby(51), standby(52)], [50, 1, 3, 0])

  // GO in a list that is not shown: only that standby moves, and the shown list stays
  await press('listgo', { list: 'Insläpp' })
  await until('C plays', () => run(3) && standby(51) === 4)
  assert.deepEqual([data.state.list, data.state.standby, !!run(1)], [50, 1, false])
  await sleep(400)
  await press('go')
  await until('A plays too', () => run(1) && run(3) && data.state.standby === 2)

  // The same number in both lists
  await press('cuestart', { cue: 'Insläpp/2' })
  await until('D plays, not B', () => run(4) && !run(2))
  assert.equal(getValues(data).current_list, 'Insläpp')

  // Pause and stop reach one list
  await press('listpause', { list: 'Insläpp' })
  await until('the list is paused', () => [3, 4].every((id) => run(id).state === 'paused') && run(1).state === 'running')
  await press('listpause', { list: '#51' })
  await until('the list goes on', () => [3, 4].every((id) => run(id).state === 'running'))
  await press('liststop', { list: 'Insläpp', fade: '0' })
  await until('the list is stopped', () => !run(3) && !run(4) && run(1))

  // Show a list. Its standby is where the GO left it, and what plays goes on
  await press('listshow', { list: '2' })
  await until('shown', () => data.state.list === 51 && data.state.standby === 4 && run(1))
  await press('listmove', { by: -1 })
  await until('back', () => data.state.list === 50 && data.state.standby === 2)
  await press('listmove', { by: 9 })
  await until('the last list', () => data.state.list === 52)
  await press('listgo', { list: 'Tom' })
  await press('listshow', { list: 'Nope' })
  await until('refused', () => refused.length === 2)
  await press('listshow', { list: 'Insläpp' })
  await sleep(400)
  await press('listgo', { list: 'Insläpp' })
  await until('D plays, and the list is at its end', () => run(4) && standby(51) === 0 && standby(50) === 2)
  assert.equal(ended(), null)
  link.close()
})
