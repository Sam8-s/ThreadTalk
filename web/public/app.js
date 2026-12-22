'use strict';

(() => {
    const statusBadge = document.getElementById('status-badge');
    const leaveBtn = document.getElementById('leave-btn');
    const loginScreen = document.getElementById('login-screen');
    const chatScreen = document.getElementById('chat-screen');
    const loginForm = document.getElementById('login-form');
    const usernameInput = document.getElementById('username-input');
    const joinBtn = document.getElementById('join-btn');
    const loginError = document.getElementById('login-error');
    const userCount = document.getElementById('user-count');
    const userList = document.getElementById('user-list');
    const messages = document.getElementById('messages');
    const pmBanner = document.getElementById('pm-banner');
    const pmBannerText = document.getElementById('pm-banner-text');
    const pmCancelBtn = document.getElementById('pm-cancel-btn');
    const chatForm = document.getElementById('chat-form');
    const messageInput = document.getElementById('message-input');

    const MAX_LINE_BYTES = 1024;
    const textEncoder = new TextEncoder();

    let ws = null;
    let myName = '';
    let pendingName = '';
    let pmTarget = '';
    let userLeftIntentionally = false;
    const onlineUsers = new Set();

    function setStatus(kind, label) {
        statusBadge.textContent = label;
        statusBadge.className = `status status-${kind}`;
    }

    function showLoginError(text) {
        loginError.textContent = text;
        loginError.classList.remove('hidden');
    }

    function clearLoginError() {
        loginError.textContent = '';
        loginError.classList.add('hidden');
    }

    /* Split "CMD rest of line" on the first space only */
    function splitFirstSpace(str) {
        const idx = str.indexOf(' ');
        if (idx === -1) {
            return [str, ''];
        }
        return [str.slice(0, idx), str.slice(idx + 1)];
    }

    /* Render chat entries using textContent ONLY (never innerHTML) */
    function appendMessage(className, prefix, body) {
        const row = document.createElement('div');
        row.className = `msg-row ${className}`;

        if (prefix) {
            const senderEl = document.createElement('span');
            senderEl.className = 'msg-sender';
            senderEl.textContent = prefix;
            row.appendChild(senderEl);
        }

        const textEl = document.createElement('span');
        textEl.textContent = body;
        row.appendChild(textEl);

        messages.appendChild(row);
        messages.scrollTop = messages.scrollHeight;
    }

    function setPmTarget(target) {
        pmTarget = target;
        if (pmTarget) {
            pmBannerText.textContent = `Private message to ${pmTarget}`;
            pmBanner.classList.remove('hidden');
            messageInput.placeholder = `Private message to ${pmTarget}...`;
            messageInput.focus();
        } else {
            pmBannerText.textContent = '';
            pmBanner.classList.add('hidden');
            messageInput.placeholder = 'Message everyone...';
        }
        renderUsers();
    }

    function renderUsers() {
        userList.textContent = '';
        const sorted = Array.from(onlineUsers).sort();
        userCount.textContent = String(sorted.length);

        for (const name of sorted) {
            const li = document.createElement('li');
            const btn = document.createElement('button');
            btn.type = 'button';
            btn.className = 'user-item';

            if (name === myName) {
                btn.textContent = `${name} (you)`;
                btn.classList.add('is-self');
                btn.disabled = true;
            } else {
                btn.textContent = name;
                if (name === pmTarget) {
                    btn.classList.add('is-active');
                }
                btn.addEventListener('click', () => {
                    if (pmTarget === name) {
                        setPmTarget('');
                    } else {
                        setPmTarget(name);
                    }
                });
            }

            li.appendChild(btn);
            userList.appendChild(li);
        }
    }

    function showLoginScreen() {
        myName = '';
        pmTarget = '';
        onlineUsers.clear();
        renderUsers();
        setPmTarget('');
        chatScreen.classList.add('hidden');
        leaveBtn.classList.add('hidden');
        loginScreen.classList.remove('hidden');
        joinBtn.disabled = false;
        usernameInput.focus();
    }

    function showChatScreen(name) {
        myName = name;
        clearLoginError();
        messages.textContent = '';
        onlineUsers.clear();
        onlineUsers.add(myName);
        setPmTarget('');
        loginScreen.classList.add('hidden');
        chatScreen.classList.remove('hidden');
        leaveBtn.classList.remove('hidden');
        appendMessage('msg-system', '', `Joined as ${myName}`);
        messageInput.focus();
    }

    function sendRawLine(line) {
        if (ws && ws.readyState === WebSocket.OPEN) {
            ws.send(line);
        }
    }

    function handleServerLine(line) {
        const [cmd, rest] = splitFirstSpace(line);

        if (cmd === 'SYS') {
            if (!myName) {
                if (rest.includes('Enter username') && pendingName) {
                    sendRawLine(pendingName);
                    pendingName = '';
                } else if (rest) {
                    showLoginError(rest);
                }
            } else {
                appendMessage('msg-system', '', rest);
            }
            return;
        }

        if (cmd === 'OK') {
            showChatScreen(rest);
            /* Request the full online user list immediately after OK */
            sendRawLine('/users');
            return;
        }

        if (cmd === 'ERR') {
            if (!myName) {
                showLoginError(rest || 'Error');
                joinBtn.disabled = false;
            } else {
                appendMessage('msg-error', 'Error:', rest || 'Unknown error');
            }
            return;
        }

        if (cmd === 'MSG') {
            const [from, text] = splitFirstSpace(rest);
            appendMessage('msg-public', `${from}:`, text);
            return;
        }

        if (cmd === 'PM') {
            const [from, text] = splitFirstSpace(rest);
            appendMessage('msg-pm', `PM from ${from}:`, text);
            return;
        }

        if (cmd === 'SENT') {
            const [to, text] = splitFirstSpace(rest);
            appendMessage('msg-pm-sent', `PM to ${to}:`, text);
            return;
        }

        if (cmd === 'JOIN') {
            if (rest) {
                onlineUsers.add(rest);
                renderUsers();
                appendMessage('msg-system', '', `${rest} joined the chat`);
            }
            return;
        }

        if (cmd === 'LEFT') {
            if (rest) {
                onlineUsers.delete(rest);
                if (pmTarget === rest) {
                    setPmTarget('');
                    appendMessage('msg-system', '', `${rest} left the chat (switched to everyone)`);
                } else {
                    appendMessage('msg-system', '', `${rest} left the chat`);
                }
                renderUsers();
            }
            return;
        }

        if (cmd === 'USERS') {
            const [, listCsv] = splitFirstSpace(rest);
            onlineUsers.clear();
            if (listCsv) {
                for (const name of listCsv.split(',')) {
                    if (name) {
                        onlineUsers.add(name);
                    }
                }
            }
            renderUsers();
            return;
        }

        /* Fallback for any unrecognized server line */
        appendMessage('msg-system', '', line);
    }

    function connectAndJoin(name) {
        clearLoginError();
        pendingName = name;
        userLeftIntentionally = false;
        joinBtn.disabled = true;

        if (ws && ws.readyState === WebSocket.OPEN) {
            sendRawLine(name);
            pendingName = '';
            return;
        }

        setStatus('connecting', 'Connecting...');
        const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
        ws = new WebSocket(`${proto}//${window.location.host}`);

        ws.addEventListener('open', () => {
            setStatus('connected', 'Connected');
        });

        ws.addEventListener('message', (event) => {
            handleServerLine(String(event.data));
        });

        ws.addEventListener('close', () => {
            setStatus('disconnected', 'Disconnected');
            joinBtn.disabled = false;
            ws = null;

            if (myName && !userLeftIntentionally) {
                appendMessage('msg-error', 'Disconnected:', 'Connection to server lost.');
                showLoginError('Disconnected from server.');
                showLoginScreen();
            } else if (!myName && !userLeftIntentionally && loginError.classList.contains('hidden')) {
                showLoginError('Could not connect to chat server.');
            }
        });

        ws.addEventListener('error', () => {
            if (!myName) {
                showLoginError('WebSocket connection error.');
            }
        });
    }

    loginForm.addEventListener('submit', (event) => {
        event.preventDefault();
        const name = usernameInput.value.trim();
        if (!name) {
            showLoginError('Please enter a username.');
            return;
        }
        connectAndJoin(name);
    });

    chatForm.addEventListener('submit', (event) => {
        event.preventDefault();
        const text = messageInput.value;
        if (!text.trim() || !ws || ws.readyState !== WebSocket.OPEN) {
            return;
        }

        const line = pmTarget ? `/msg ${pmTarget} ${text}` : text;
        const byteLen = textEncoder.encode(line).length;
        if (byteLen > MAX_LINE_BYTES) {
            appendMessage(
                'msg-error',
                'Error:',
                `Message too long (${byteLen} bytes; max ${MAX_LINE_BYTES} bytes UTF-8).`
            );
            messageInput.focus();
            return;
        }

        sendRawLine(line);
        if (!pmTarget && !text.startsWith('/')) {
            /* Server does not echo broadcasts back to sender, so display locally */
            appendMessage('msg-self', `${myName}:`, text);
        }

        messageInput.value = '';
        messageInput.focus();
    });

    pmCancelBtn.addEventListener('click', () => {
        setPmTarget('');
        messageInput.focus();
    });

    leaveBtn.addEventListener('click', () => {
        userLeftIntentionally = true;
        if (ws && ws.readyState === WebSocket.OPEN) {
            sendRawLine('/quit');
            ws.close(1000, 'User left');
        }
        clearLoginError();
        showLoginScreen();
    });

    usernameInput.focus();
})();
