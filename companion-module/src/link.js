'use strict'
const net = require('net')
const { EventEmitter } = require('events')

const RETRY_MS = 2000
const SILENT_MS = 6000 // WL Cue sends something at least every 2 seconds

/** Keeps a connection to WL Cue open and hands on what it says. Events: up, down(reason), topic(type, data), refused(error). */
class Link extends EventEmitter {
  constructor(host, port) {
    super()
    this.host = host
    this.port = port
    this.nextId = 1
    this.connected = false
    this.open()
  }

  open() {
    const socket = (this.socket = net.createConnection({ host: this.host, port: this.port }))
    let rest = '', reason = 'Connection lost'
    socket.setEncoding('utf8')
    socket.setNoDelay(true)
    socket.setTimeout(SILENT_MS)
    socket.on('data', (text) => {
      const lines = (rest + text).split('\n')
      rest = lines.pop()
      for (const line of lines) {
        let m
        try { m = JSON.parse(line) } catch { reason = 'This is not WL Cue. Check the port.'; return socket.destroy() }
        if (m?.type === 'hello' && m.app !== 'WL Cue') { reason = 'This is not WL Cue. Check the port.'; return socket.destroy() }
        this.take(m)
      }
    })
    socket.on('timeout', () => { reason = `No answer from ${this.host}`; socket.destroy() })
    socket.on('error', (e) => {
      reason = e.code === 'ECONNREFUSED' ? 'WL Cue is not running there, does not allow control from this computer, or is older than 0.2.0' : e.message
    })
    socket.on('close', () => {
      if (this.closed) return
      this.connected = false
      this.emit('down', reason)
      this.retry = setTimeout(() => this.open(), RETRY_MS)
    })
  }

  take(m) {
    if (m.type === 'hello') {
      this.connected = true
      this.emit('up', m)
    } else if (m.type === 'reply') {
      if (!m.ok) this.emit('refused', m.error)
    } else if (m.type !== 'ping') this.emit('topic', m.type, m.data)
  }

  send(cmd, args = {}) {
    if (!this.connected) return false
    this.socket.write(JSON.stringify({ id: this.nextId++, cmd, args }) + '\n')
    return true
  }

  close() {
    this.closed = true
    this.connected = false
    clearTimeout(this.retry)
    this.socket.destroy()
  }
}

module.exports = { Link }
