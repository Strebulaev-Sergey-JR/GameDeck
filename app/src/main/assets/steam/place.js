// Where the reader of a page of Steam was, and what was half written there: (this file)(null) tells
// it, (this file)(place) puts it back. Only the large fields, where people write; never one where a
// password or a card's number goes.
(function (place) {
    'use strict';
    var areas = function () { return Array.prototype.slice.call(document.querySelectorAll('textarea')); };
    var name = function (area, index) { return area.id || area.name || '#' + index; };
    if (!place) {
        var written = {};
        areas().forEach(function (area, index) { if (area.value) written[name(area, index)] = area.value; });
        return { y: Math.round(window.scrollY), written: written };
    }
    // The newer pages build themselves after they have loaded, so it takes a few goes.
    var tries = 0;
    (function put() {
        areas().forEach(function (area, index) {
            var words = place.written[name(area, index)];
            if (words === undefined || area.value) return;
            area.value = words;
            area.dispatchEvent(new Event('input', { bubbles: true }));
        });
        window.scrollTo(0, place.y);
        if (Math.abs(window.scrollY - place.y) > 4 && ++tries < 10) setTimeout(put, 500);
    })();
    return null;
})
