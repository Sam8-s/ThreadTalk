'use strict';

const http = require('http');
const net = require('net');
const path = require('path');
const express = require('express');
const { WebSocket, WebSocketServer } = require('ws');

const WEB_PORT = 3000;
const TCP_HOST = '127.0.0.1';
const TCP_PORT = 8080;

const app = express();
app.use(express.static(path.join(__dirname, 'public')));

const server = http.createServer(app);
const wss = new WebSocketServer({ server });

function closeWsSafely(ws, code, reason) {
    if (ws.readyState === WebSocket.OPEN || ws.readyState === WebSocket.CONNECTING) {
        ws.close(code, reason);
    }
}

function sendWsLine(ws, line) {
    if (ws.readyState === WebSocket.OPEN) {
        ws.send(line);
    }
}

wss.on('connection', (ws) => {
    let tcpBuffer = '';
    let closing = false;

    /* Open one dedicated TCP connection to the C server for this browser tab */
    const tcp = net.createConnection({ host: TCP_HOST, port: TCP_PORT });

    function tearDown(reason) {
        if (closing) {
            return;
        }
        closing = true;
        if (!tcp.destroyed) {
            tcp.destroy();
        }
        closeWsSafely(ws, 1000, reason || 'Connection closed');
    }

    /* Forward complete '\n'-delimited lines from TCP to WebSocket */
    tcp.on('data', (chunk) => {
        tcpBuffer += chunk.toString('utf8');

        let newlineIdx;
        while ((newlineIdx = tcpBuffer.indexOf('\n')) !== -1) {
            let line = tcpBuffer.slice(0, newlineIdx);
            tcpBuffer = tcpBuffer.slice(newlineIdx + 1);
            if (line.endsWith('\r')) {
                line = line.slice(0, -1);
            }
            sendWsLine(ws, line);
        }
    });

    tcp.on('end', () => {
        tearDown('Server closed connection');
    });

    tcp.on('close', () => {
        tearDown('Server disconnected');
    });

    /* Must not crash if the C server is down or drops the connection */
    tcp.on('error', (err) => {
        console.error(`TCP error (${TCP_HOST}:${TCP_PORT}): ${err.message}`);
        sendWsLine(ws, 'ERR chat server unavailable');
        tearDown('Chat server unavailable');
    });

    /* Strip any embedded newlines from browser input and append exactly one */
    ws.on('message', (data) => {
        const raw = typeof data === 'string' ? data : data.toString('utf8');
        const clean = raw.replace(/[\r\n]/g, '');
        if (clean.length === 0) {
            return;
        }
        if (!tcp.destroyed && tcp.writable) {
            tcp.write(clean + '\n', 'utf8');
        }
    });

    ws.on('close', () => {
        tearDown('Browser disconnected');
    });

    ws.on('error', (err) => {
        console.error(`WebSocket error: ${err.message}`);
        tearDown('WebSocket error');
    });
});

server.on('error', (err) => {
    console.error(`HTTP server error: ${err.message}`);
    process.exit(1);
});

server.listen(WEB_PORT, () => {
    console.log(`Web bridge listening on http://localhost:${WEB_PORT}`);
    console.log(`Forwarding WebSockets to C server at ${TCP_HOST}:${TCP_PORT}`);
});
