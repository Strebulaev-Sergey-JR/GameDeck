// Deviant's own look for Steam's pages. The app runs this file as a function in every page of Steam,
// before the page's own scripts: (this file)({css, colors}).
(function (config) {
    'use strict';
    if (window.top !== window || window.__deviant) return;
    window.__deviant = true;

    var host = location.hostname, path = location.pathname;
    // Where a password or money is typed, or things change hands (the market, trades, the inventory),
    // only colours change: nothing there is hidden or moved.
    var careful = /^(login|checkout)\./.test(host) || /^\/(login|join|cart|checkout|account|steamaccount|digitalgiftcards|phone|twofactor|market|tradeoffer)\b/.test(path)
        || /\/(tradeoffers|inventory)\b/.test(path);
    var chat = host === 'steam-chat.com' || /^\/chat\b/.test(path);
    var kind = chat ? 'dv-chat' : /steamcommunity\.com$/.test(host) ? 'dv-community' : 'dv-store';

    var vars = Object.keys(config.colors).map(function (name) {
        return '--dv-' + name + ':' + config.colors[name] + ';';
    }).join('');
    var style = document.createElement('style');
    style.id = 'dv-style';
    style.textContent = ':root{' + vars + '}\n' + config.css;

    function dress() {
        var page = document.documentElement;
        if (!page) return false;
        page.classList.add('dv', kind);
        if (config.shell) page.classList.add('dv-shell');
        if (careful) page.classList.add('dv-careful');
        // Last in the page, so that it has the last word over Steam's own sheets.
        var into = document.body || document.head || page;
        if (style.parentNode !== into) into.appendChild(style);
        return true;
    }

    function ready(work) {
        if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', work);
        else work();
    }

    if (!dress()) {
        new MutationObserver(function (_, observer) {
            if (dress()) observer.disconnect();
        }).observe(document, { childList: true });
    }
    ready(function () {
        dress();
        // Steam's chat replaces the whole body's content; the sheet goes back if it went with it.
        new MutationObserver(function () {
            if (!style.isConnected) dress();
        }).observe(document.documentElement, { childList: true, subtree: true });
        if (chat) messenger(config.back);
    });

    // The chat as phones know it: the list of friends, and a conversation over the whole screen.
    function messenger(label) {
        var page = document.documentElement;
        var back = document.createElement('button');
        back.id = 'dv-back';
        back.type = 'button';
        back.textContent = '‹';
        back.setAttribute('aria-label', label || 'Back');
        back.addEventListener('click', function () { page.classList.remove('dv-talking'); });
        document.body.appendChild(back);
        new MutationObserver(function () {
            if (!back.isConnected) document.body.appendChild(back);
        }).observe(document.body, { childList: true });
        document.addEventListener('click', function (event) {
            var target = event.target;
            if (!target.closest || !target.closest('.friendsListContainer')) return;
            if (target.closest('.friend, .ChatRoomListGroupItem, .chatRoomVoiceChannel')) page.classList.add('dv-talking');
        }, true);
    }
})
