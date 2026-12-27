'use strict'
// Startar det riktiga WL Cue och läser nedräkningen på samma sätt som WL TIMER gör (OSC över TCP med SLIP, som i QLab 5).
//   WLCUE_APP="<WL Cue>" node --test tests/countdown.test.js
// Med WLTIMER_SRC="<wl-timer>/src/main" används i stället WL TIMERs egen kod.
const test = require('node:test')
const assert = require('node:assert/strict')
const { spawn } = require('node:child_process')
const fs = require('node:fs')
const net = require('node:net')
const os = require('node:os')
const path = require('node:path')
const { Link } = require('../companion-module/src/link')

const CONTROL = 4974, PORT = 53974
const sleep = (ms) => new Promise((r) => setTimeout(r, ms))
async function until(what, check, ms = 8000) {
  for (const end = Date.now() + ms; !check(); await sleep(20)) if (Date.now() > end) assert.fail(`Never happened: ${what}`)
}

function wav(seconds) {
  const size = seconds * 48000 * 4, b = Buffer.alloc(44 + size)
  b.write('RIFF'); b.writeUInt32LE(36 + size, 4); b.write('WAVEfmt ', 8); b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(2, 22)
  b.writeUInt32LE(48000, 24); b.writeUInt32LE(192000, 28); b.writeUInt16LE(4, 32); b.writeUInt16LE(16, 34); b.write('data', 36); b.writeUInt32LE(size, 40)
  return b
}

const pad = (s) => { const b = Buffer.from(s); return Buffer.concat([b, Buffer.alloc(4 - (b.length % 4))]) }
const message = (address, arg) => Buffer.concat([Buffer.from([0xc0]), pad(address), arg === undefined ? pad(',') : Buffer.concat([pad(',s'), pad(arg)]), Buffer.from([0xc0])])

/** En klient som frågar som WL TIMER. */
class Reader {
  constructor() {
    this.replies = []
    this.updates = 0
    this.socket = net.connect(PORT, '127.0.0.1')
    this.socket.on('error', () => {})
    this.closed = false
    this.socket.on('close', () => { this.closed = true })
    let rest = Buffer.alloc(0)
    this.socket.on('data', (d) => {
      rest = Buffer.concat([rest, d])
      for (let i; (i = rest.indexOf(0xc0)) >= 0; rest = rest.subarray(i + 1)) {
        if (i === 0) continue
        const p = Buffer.from(rest.subarray(0, i).toString('latin1').replace(/\xdb\xdc/g, '\xc0').replace(/\xdb\xdd/g, '\xdb'), 'latin1')
        const end = p.indexOf(0), address = p.toString('utf8', 0, end)
        if (address.startsWith('/update/')) { this.updates++; continue }
        const from = ((end + 4) & ~3) + 4
        this.replies.push({ address, ...JSON.parse(p.toString('utf8', from, p.indexOf(0, from))) })
      }
    })
  }
  async ask(address, arg) {
    this.replies = []
    this.socket.write(message(address, arg))
    await until(address, () => this.replies.length)
    return this.replies[0].data
  }
  async playing() {
    const out = []
    for (const { uniqueID } of await this.ask('/workspace/WLCUE/runningOrPausedCues/uniqueIDs'))
      out.push(await this.ask(`/workspace/WLCUE/cue_id/${uniqueID}/valuesForKeys`, JSON.stringify(['uniqueID', 'number', 'displayName', 'type', 'isRunning', 'isPaused', 'isActionRunning', 'currentDuration', 'actionElapsed', 'infiniteLoop'])))
    return out
  }
}

test('countdown for WL TIMER', { skip: !process.env.WLCUE_APP && 'WLCUE_APP is not set', timeout: 90000 }, async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'wlcue-countdown-'))
  const file = path.join(dir, 'Föreställning.wlcue')
  fs.writeFileSync(path.join(dir, 'ton.wav'), wav(20))
  fs.writeFileSync(path.join(dir, 'pling.wav'), wav(1))
  fs.writeFileSync(file, JSON.stringify({
    format: 'wlcue', version: 1, outputs: [{ name: 'Stage', display: -1, width: 320, height: 180 }],
    cues: [
      { id: 1, type: 'audio', number: '1', name: 'Åska', file: 'ton.wav' },
      { id: 2, type: 'audio', number: '2', name: 'Slinga', file: 'pling.wav', loops: 0 },
      { id: 3, type: 'audio', number: '3', name: 'Sen', file: 'ton.wav', pre_wait: 30 },
    ],
  }))
  const app = spawn(process.env.WLCUE_APP, [file, '--control-port', String(CONTROL), '--countdown-port', String(PORT)], { stdio: 'inherit' })
  const link = new Link('127.0.0.1', CONTROL)
  let state = null, r = null, timer = null
  link.on('topic', (type, value) => { if (type === 'state') state = value })
  t.after(() => { link.close(); r?.socket.destroy(); timer?.disconnect(); app.kill('SIGKILL') })
  await until('the program starts', () => state, 30000)

  r = new Reader()
  assert.equal((await r.ask('/workspaces'))[0].displayName, 'Föreställning')
  assert.equal(await r.ask('/workspace/WLCUE/connect'), 'ok:view')
  r.socket.write(message('/updates', '1'))
  assert.deepEqual(await r.playing(), [])

  const before = r.updates
  link.send('cue.start', { cue: '1' })
  await until('a push when a cue starts', () => r.updates > before)
  const [a] = await r.playing()
  assert.deepEqual([a.number, a.displayName, a.type, a.isRunning, a.isActionRunning, a.infiniteLoop], ['1', 'Åska', 'Audio', true, true, false])
  assert.ok(Math.abs(a.currentDuration - 20) < 0.05 && a.actionElapsed < 2, JSON.stringify(a))
  const at = Date.now()
  await sleep(1000)
  const [b] = await r.playing()
  assert.ok(Math.abs(b.actionElapsed - a.actionElapsed - (Date.now() - at) / 1000) < 0.25, 'the time runs at normal speed')

  link.send('pauseAll', { on: true })
  await until('paused', () => state.running[0]?.state === 'paused')
  const [p] = await r.playing()
  await sleep(300)
  assert.deepEqual([p.isPaused, p.isActionRunning, (await r.playing())[0].actionElapsed], [true, false, p.actionElapsed])
  link.send('stopNow')
  await until('stopped', () => !state.running.length)

  link.send('cue.start', { cue: '2' })
  link.send('cue.start', { cue: '3' })
  await until('two cues', () => state.running.length === 2)
  const two = await r.playing()
  assert.equal(two.find((c) => c.number === '2').infiniteLoop, true)
  assert.equal(two.find((c) => c.number === '3').isActionRunning, false, 'pre-wait is not counted down')
  link.send('stopNow')

  // Ingenting den här vägen får styra visningen.
  for (const x of ['/go', '/workspace/WLCUE/go', '/cue/1/start', '/workspace/WLCUE/cue/1/start']) r.socket.write(message(x))
  await sleep(400)
  assert.equal(state.running.length, 0)
  assert.equal(r.closed, false)

  // En webbsida som försöker nå porten kopplas ner.
  const web = new Reader()
  web.socket.write('GET / HTTP/1.1\r\n\r\n')
  await until('a web page is disconnected', () => web.closed)

  if (process.env.WLTIMER_SRC) {
    const { QLabClient } = require(path.resolve(process.env.WLTIMER_SRC, 'qlab'))
    const { defaultSettings } = require(path.resolve(process.env.WLTIMER_SRC, 'model'))
    timer = new QLabClient()
    timer.configure({ ...defaultSettings().qlab, enabled: true, port: PORT })
    await until('WL TIMER connects', () => timer.snapshot().status.state === 'ok')
    link.send('cue.start', { cue: '1' })
    await until('WL TIMER counts down', () => timer.snapshot().active)
    await sleep(1500)
    const s = timer.snapshot(), left = state.running[0].left
    assert.deepEqual([s.name, s.number, s.running], ['Åska', '1', true])
    assert.ok(Math.abs(Number(s.text.split(':').pop()) - left) <= 1, `${s.text} in WL TIMER, ${left} s in WL Cue`)
    link.send('stopNow')
    await until('the countdown goes away', () => !timer.snapshot().active)
  }
})
