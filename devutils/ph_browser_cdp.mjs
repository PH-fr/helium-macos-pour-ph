export function connectBrowserPipe(browser, onEvent = () => {}) {
  let nextId = 0
  let buffer = ''
  const pending = new Map()
  const input = browser.stdio[3]
  const output = browser.stdio[4]
  input.on('error', () => {})
  output.setEncoding('utf8')
  output.on('data', chunk => {
    buffer += chunk
    for (let end = buffer.indexOf('\x00'); end >= 0; end = buffer.indexOf('\x00')) {
      const event = JSON.parse(buffer.slice(0, end))
      buffer = buffer.slice(end + 1)
      onEvent(event)
      pending.get(event.id)?.(event)
    }
  })

  return function send(method, params = {}, sessionId) {
    const id = ++nextId
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        pending.delete(id)
        reject(new Error('Délai du navigateur dépassé pour ' + method))
      }, 10000)
      pending.set(id, event => {
        clearTimeout(timer)
        pending.delete(id)
        if (event.error) reject(new Error(event.error.message))
        else resolve(event.result)
      })
      input.write(JSON.stringify({ id, method, params, sessionId }) + '\x00')
    })
  }
}
