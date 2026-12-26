// Tells the app whether the page of Steam's chat holds the microphone: that is how it knows that a
// conversation by voice goes on. And lets the app turn the microphone off: the others then get
// silence, and the talk goes on.
(function () {
    'use strict';
    if (window.top !== window || window.__dvTalking) return;
    var streams = [];
    var muted = false;
    function hush(stream) {
        stream.getAudioTracks().forEach(function (track) { track.enabled = !muted; });
    }
    function keep(stream) {
        streams.push(stream);
        // One taken anew while the microphone is off is as silent as the ones before.
        hush(stream);
        return stream;
    }
    window.__dvMute = function (on) {
        muted = on;
        streams.forEach(hush);
    };
    window.__dvTalking = function () {
        return streams.some(function (stream) {
            return stream.getAudioTracks().some(function (track) { return track.readyState === 'live'; });
        });
    };
    var devices = navigator.mediaDevices;
    if (devices && devices.getUserMedia) {
        var modern = devices.getUserMedia.bind(devices);
        devices.getUserMedia = function (wanted) { return modern(wanted).then(keep); };
    }
    // Steam's chat asks the old way.
    ['getUserMedia', 'webkitGetUserMedia'].forEach(function (name) {
        var old = navigator[name];
        if (!old) return;
        navigator[name] = function (wanted, done, failed) {
            old.call(navigator, wanted, function (stream) { done(keep(stream)); }, failed);
        };
    });
})();
