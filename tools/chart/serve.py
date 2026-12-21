#!/usr/bin/env python3
"""Chart server for this computer only: page on http://127.0.0.1:8765, patterns set by POST /set."""
import http.server,json,os
S={'id':0,'kind':'aim','msg':'Поставь телефон напротив экрана'}; shown=-1; D=os.path.dirname(os.path.abspath(__file__))
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self,*a): pass
    def out(self,b,t='application/json'): self.send_response(200); self.send_header('Content-Type',t); self.send_header('Cache-Control','no-store'); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        global shown
        if self.path=='/': self.out(open(D+'/chart.html','rb').read(),'text/html; charset=utf-8')
        elif self.path=='/state': self.out(json.dumps(S).encode())
        elif self.path.startswith('/shown'): shown=int(self.path.split('=')[1]); self.out(b'{}')
        elif self.path=='/seen': self.out(json.dumps(shown).encode())
        else: self.send_error(404)
    def do_POST(self):
        global S
        i=S['id']+1; S=json.loads(self.rfile.read(int(self.headers['Content-Length']))); S['id']=i; self.out(json.dumps(i).encode())
http.server.ThreadingHTTPServer(('127.0.0.1',8765),H).serve_forever()
