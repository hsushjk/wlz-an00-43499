/* ZN WebUI bridge shim for Magisk — prepended to the official ZN webroot JS.
 * Emulates the KSU/APatch WebView bridge `ksu.exec(cmd, optsJson, callbackName)`
 * by POSTing the command to a local, whitelisted CGI endpoint. */
(function () {
  function decode(s) {
    try { return decodeURIComponent(escape(atob(s))); }
    catch (e) { try { return atob(s); } catch (e2) { return ''; } }
  }
  window.ksu = {
    exec: function (cmd, optsJson, cbName) {
      var cb = window[cbName];
      fetch('/cgi-bin/exec.sh', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
        body: cmd
      }).then(function (r) { return r.json(); })
        .then(function (j) {
          if (typeof cb === 'function') cb(j.errno, decode(j.stdout || ''), decode(j.stderr || ''));
        }).catch(function (e) {
          if (typeof cb === 'function') cb(-1, '', String(e));
        });
    }
  };
})();
