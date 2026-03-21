'use strict';

const http = require('http');
const fs   = require('fs');
const path = require('path');
const net  = require('net');
const { exec } = require('child_process');
const { WebSocketServer, WebSocket } = require('ws');

// ── CONFIG ───────────────────────────────────────────
const ESP_HOST    = '192.168.4.1';
const ESP_PORT    = 9000;
const HTTP_PORT   = 3000;
const VERSION     = require('./package.json').version;
const WIFI_SSID   = 'Zobcore';
const WIFI_PASS   = 'Uusipiha';

// ── LOGGING ──────────────────────────────────────────
const LOG_DIR = path.join(__dirname, 'logs');
fs.mkdirSync(LOG_DIR, { recursive: true });
let _logDate   = null;
let _logStream = null;

function logDate() { return new Date().toISOString().slice(0, 10); }

function logStream() {
  const d = logDate();
  if (d !== _logDate) {
    if (_logStream) _logStream.end();
    _logDate   = d;
    _logStream = fs.createWriteStream(path.join(LOG_DIR, 'zobcore-session-' + d + '.log'), { flags: 'a' });
  }
  return _logStream;
}

function ts()          { return new Date().toISOString().replace('T',' ').slice(0,23); }
function log(tag, msg) {
  const line = '['+ts()+'] ['+tag+'] '+msg;
  console.log(line);
  logStream().write(line + '\n');
}

// ── HTTP ─────────────────────────────────────────────
const STATIC = {
  '/':                    'control-panel.html',
  '/index.html':          'control-panel.html',
  '/tekninen-kuvaus.html':          'docs/tekninen-kuvaus.html',
  '/docs/tekninen-kuvaus.html':     'docs/tekninen-kuvaus.html',
  '/log-analyzer.html':             'docs/log-analyzer.html',
  '/docs/log-analyzer.html':        'docs/log-analyzer.html',
};

const httpServer = http.createServer((req, res) => {
  if (req.method !== 'GET') { res.writeHead(405); res.end(); return; }

  // /log or /log?date=2026-03-21 — serve a session log file
  const logMatch = req.url.match(/^\/log(?:\?date=([\d-]+))?$/);
  if (logMatch) {
    const date = (logMatch[1] && /^\d{4}-\d{2}-\d{2}$/.test(logMatch[1]))
      ? logMatch[1] : logDate();
    const file = path.join(LOG_DIR, 'zobcore-session-' + date + '.log');
    fs.stat(file, (err) => {
      if (err) { res.writeHead(404); res.end('No log for ' + date); return; }
      res.writeHead(200, {
        'Content-Type': 'text/plain; charset=utf-8',
        'Content-Disposition': 'attachment; filename="zobcore-session-' + date + '.log"',
      });
      fs.createReadStream(file).pipe(res);
    });
    return;
  }

  const file = STATIC[req.url];
  if (file) {
    fs.readFile(path.join(__dirname, file), 'utf8', (err, data) => {
      if (err) { res.writeHead(404); res.end(file + ' not found'); return; }
      const html = data.replace(/\{\{WIFI_SSID\}\}/g, WIFI_SSID)
                       .replace(/\{\{WIFI_PASS\}\}/g, WIFI_PASS);
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      res.end(html);
    });
  } else {
    res.writeHead(404); res.end();
  }
});

// ── WEBSOCKET ─────────────────────────────────────────
const wss     = new WebSocketServer({ server: httpServer });
const clients = new Set();

wss.on('connection', ws => {
  clients.add(ws);
  log('WS', 'Browser connected ('+clients.size+' total)');
  ws.send('VERSION server ser-' + VERSION);
  // Reset TCP backoff so reconnection is fast when a client opens the panel
  if (!tcpConnected) { clearTimeout(tcpTimer); tcpDelay = 1000; tcpTimer = setTimeout(tcpConnect, 100); }

  ws.on('message', data => {
    const cmd = data.toString().trim();
    log('WS>', cmd);

    // PING PROXY <timestamp> — intercept and respond directly
    if (cmd.startsWith('PING PROXY')) {
      ws.send(cmd.replace('PING PROXY', 'PONG PROXY'));
      return;
    }

    // RECONNECT_ESP — drop current TCP socket and reconnect immediately
    if (cmd === 'RECONNECT_ESP') {
      log('TCP', 'Reconnect requested by browser');
      tcpDelay = 1000;
      if (tcpConnected) {
        tcpReconnectImmediate = true;
        tcpSocket.destroy(); // close event fires → reconnects in 100ms
      } else {
        clearTimeout(tcpTimer);
        tcpTimer = setTimeout(tcpConnect, 100);
      }
      return;
    }

    tcpSend(cmd);
  });

  ws.on('close', () => {
    clients.delete(ws);
    log('WS', 'Disconnected ('+clients.size+' remaining)');
  });

  ws.on('error', err => log('WS', 'Error: '+err.message));
});

function broadcast(msg) {
  for (const c of clients)
    if (c.readyState === WebSocket.OPEN) c.send(msg);
}

// ── TCP CLIENT — connects to ESP ──────────────────────
let tcpSocket             = null;
let tcpConnected          = false;
let tcpTimer              = null;
let tcpDelay              = 1000;
let tcpBuf                = '';
let tcpReconnectImmediate = false;

function tcpConnect() {
  clearTimeout(tcpTimer);
  log('TCP', 'Connecting to '+ESP_HOST+':'+ESP_PORT+'...');
  tcpSocket = new net.Socket();
  const thisSocket = tcpSocket;

  const connectTimer = setTimeout(() => thisSocket.destroy(), 5000);

  thisSocket.connect(ESP_PORT, ESP_HOST, () => {
    clearTimeout(connectTimer);
    tcpConnected = true;
    tcpDelay     = 1000;
    log('TCP', 'Connected to ESP');
  });

  thisSocket.on('data', data => {
    tcpBuf += data.toString();
    let i;
    while ((i = tcpBuf.indexOf('\n')) !== -1) {
      const msg = tcpBuf.slice(0, i).trim();
      tcpBuf = tcpBuf.slice(i + 1);
      if (!msg) continue;
      log('<TCP', msg);
      broadcast(msg);
    }
  });

  thisSocket.on('close', () => {
    clearTimeout(connectTimer);
    if (thisSocket !== tcpSocket) return; // stale socket — a newer one took over
    tcpConnected = false;
    const delay = tcpReconnectImmediate ? 100 : tcpDelay;
    tcpReconnectImmediate = false;
    log('TCP', 'Disconnected — retrying in '+(delay/1000)+'s');
    tcpTimer = setTimeout(tcpConnect, delay);
    tcpDelay = Math.min(tcpDelay * 2, 5000);
  });

  thisSocket.once('error', () => clearTimeout(connectTimer));
  thisSocket.on('error', err => log('TCP', 'Error: '+err.message));
}

function tcpSend(cmd) {
  if (!tcpConnected) { log('TCP', 'NOT SENT (no ESP connection): '+cmd); return; }
  tcpSocket.write(cmd + '\n');
  log('>TCP', cmd);
}

// ── START ─────────────────────────────────────────────
httpServer.listen(HTTP_PORT, () => {
  const url = 'http://localhost:'+HTTP_PORT;
  log('SYS', 'Zobcore -> '+url);
  log('SYS', 'ESP: '+ESP_HOST+':'+ESP_PORT);

  const cmd = process.platform === 'win32' ? 'start' :
              process.platform === 'darwin' ? 'open' : 'xdg-open';
  exec(cmd + ' ' + url);
});

log('SYS', '─── session start ───────────────────────────────────');
tcpConnect();

// ── GRACEFUL SHUTDOWN ─────────────────────────────────
// Must use terminate() not close() on WS clients — close() waits for
// handshake and hangs if connections are still open.
process.on('SIGINT', () => {
  log('SYS', 'Shutting down...');
  for (const client of clients) client.terminate();
  if (tcpSocket) tcpSocket.destroy();
  httpServer.close(() => process.exit(0));
});
