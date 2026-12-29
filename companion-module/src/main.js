'use strict'
const { InstanceBase, InstanceStatus, runEntrypoint } = require('@companion-module/base')
const { Link } = require('./link')
const { getActions } = require('./actions')
const { getFeedbacks, USES } = require('./feedbacks')
const { getVariables, getValues } = require('./variables')
const { getPresets } = require('./presets')

const PORT = 4873

class WlCue extends InstanceBase {
  /** What WL Cue last told us. Always the same object, since actions and feedbacks hold on to it. */
  data = { state: null, show: null, version: '' }
  values = {}
  shape = ''

  async init(config) { await this.configUpdated(config) }

  async destroy() { this.disconnect() }

  getConfigFields() {
    return [
      { type: 'static-text', id: 'info', width: 12, label: '', value: 'Needs WL Cue 0.2.0 or later, and 0.5.1 or later for several cue lists. In WL Cue, open Window, Settings. If Companion runs on another computer, choose "The whole network" under Bitfocus Companion.' },
      { type: 'textinput', id: 'host', label: 'IP address of the computer with WL Cue', width: 8, default: '127.0.0.1', tooltip: '127.0.0.1 is this computer' },
      { type: 'number', id: 'port', label: 'Companion port', width: 4, default: PORT, min: 1, max: 65535 },
    ]
  }

  async configUpdated(config) {
    this.disconnect()
    this.define()
    this.refresh()
    const host = String(config.host || '').trim()
    if (!host) return this.updateStatus(InstanceStatus.BadConfig, 'Enter the IP address')
    this.updateStatus(InstanceStatus.Connecting)
    const link = (this.link = new Link(host, Number(config.port) || PORT))
    link.on('up', (hello) => {
      this.data.version = hello.version || ''
      this.reason = ''
      this.updateStatus(InstanceStatus.Ok)
      this.checkFeedbacks('connected')
    })
    link.on('down', (reason) => {
      if (this.reason !== reason) this.log('warn', reason)
      this.reason = reason
      this.updateStatus(InstanceStatus.ConnectionFailure, reason)
      this.forget()
    })
    link.on('refused', (error) => this.log('warn', error))
    link.on('topic', (type, value) => this.take(type, value))
  }

  disconnect() {
    this.link?.close()
    this.link = null
    this.clearData()
  }

  clearData() { Object.assign(this.data, { state: null, show: null, version: '' }) }

  /** The connection is gone. Cues stay in the lists, but no button may look live. */
  forget() {
    if (!this.data.state && !this.data.show && !this.data.version) return
    this.clearData()
    this.refresh()
  }

  take(type, value) {
    if (type !== 'state' && type !== 'show') return
    this.data[type] = value
    this.define()
    this.setValues()
    this.checkFeedbacks(...USES[type])
  }

  /** The cues and outputs are part of the definitions, so renew these when they change. */
  define() {
    const { show } = this.data
    const shape = JSON.stringify([this.label, show?.cues.map((c) => [c.id, c.number, c.name, c.type, c.depth, c.list]), show?.outputs.map((o) => o.name), show?.lists?.map((l) => [l.id, l.name])])
    // Keep the lists after a lost connection, so that open menus and buttons do not lose their choices.
    if (shape === this.shape || (this.shape && !show)) return
    this.shape = shape
    const context = { data: this.data, isConnected: () => !!this.link?.connected, send: (cmd, args) => this.send(cmd, args), warn: (t) => this.log('warn', t) }
    this.setActionDefinitions(getActions(context))
    this.setFeedbackDefinitions(getFeedbacks(context))
    this.setVariableDefinitions(getVariables(this.data))
    this.setPresetDefinitions(getPresets(this.data, this.label))
    this.values = {}
  }

  setValues() {
    const next = getValues(this.data)
    const changed = {}
    for (const [k, v] of Object.entries(next)) if (this.values[k] !== v) changed[k] = v
    for (const k of Object.keys(this.values)) if (!(k in next)) changed[k] = undefined
    this.values = next
    if (Object.keys(changed).length) this.setVariableValues(changed)
  }

  refresh() {
    this.setValues()
    this.checkFeedbacks()
  }

  send(cmd, args) {
    if (!this.link?.send(cmd, args)) this.log('warn', 'Not connected to WL Cue')
  }
}

runEntrypoint(WlCue, [])
