// Vein Remote browser viewer. Only the local browser is a client of this
// helper. The remote desktop still uses the authenticated Vein UDP protocol.
package main

import (
	"context"
	"crypto/rand"
	"crypto/subtle"
	"embed"
	"flag"
	"fmt"
	"io/fs"
	"net"
	"net/http"
	"os"
	"sync/atomic"
	"time"

	"github.com/gorilla/websocket"
)

//go:embed static/*
var assets embed.FS
var release = "dev"

type viewer struct {
	host, token string
	library     library
	active      atomic.Int32
	last        atomic.Int64
}

func (v *viewer) handler() http.Handler {
	files, _ := fs.Sub(assets, "static")
	static := http.FileServer(http.FS(files))
	upgrade := websocket.Upgrader{CheckOrigin: func(r *http.Request) bool {
		return r.Header.Get("Origin") == "http://"+v.host
	}}
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Host != v.host || r.Method != "GET" {
			http.Error(w, "Local viewer only", http.StatusForbidden)
			return
		}
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("X-Frame-Options", "DENY")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; connect-src 'self' ws://"+v.host+
			"; script-src 'self' 'wasm-unsafe-eval'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'; object-src 'none'")
		if r.URL.Path != "/session" {
			static.ServeHTTP(w, r)
			return
		}
		socket, err := upgrade.Upgrade(w, r, nil)
		if err != nil {
			return
		}
		defer socket.Close()
		socket.SetReadLimit(8192)
		socket.SetReadDeadline(time.Now().Add(5 * time.Second))
		kind, token, err := socket.ReadMessage()
		if err != nil || kind != websocket.TextMessage || subtle.ConstantTimeCompare(token, []byte(v.token)) != 1 {
			return
		}
		socket.SetReadDeadline(time.Time{})
		v.active.Add(1)
		defer func() { v.last.Store(time.Now().Unix()); v.active.Add(-1) }()
		done := make(chan struct{})
		defer close(done)
		commands := make(chan request, 64)
		go func() {
			defer close(commands)
			cancel := func() {}
		read:
			for {
				var r request
				if socket.ReadJSON(&r) != nil {
					break
				}
				// A queued Disconnect must also interrupt DNS and the UDP dial.
				switch r.Action {
				case "pair", "connect":
					cancel()
					r.dial, cancel = context.WithCancel(context.Background())
				case "disconnect":
					cancel()
				}
				select {
				case commands <- r:
				case <-done:
					break read
				}
			}
			cancel()
		}()
		c := browser{socket, v.library, commands}
		c.run()
	})
}

func main() {
	manual := flag.Bool("no-open", false, "print a private local launch URL instead of opening a browser")
	version := flag.Bool("version", false, "print the viewer version")
	flag.Parse()
	if *version {
		fmt.Println(release)
		return
	}
	l, err := openLibrary()
	if err != nil {
		notify(err.Error())
		os.Exit(1)
	}
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		notify("Cannot open a local viewer port.")
		os.Exit(1)
	}
	v := &viewer{host: listener.Addr().String(), token: rand.Text(), library: l}
	v.last.Store(time.Now().Unix())
	server := &http.Server{Handler: v.handler(), ReadHeaderTimeout: 5 * time.Second, IdleTimeout: 30 * time.Second}
	go func() {
		for range time.Tick(10 * time.Second) {
			if v.active.Load() == 0 && time.Now().Unix()-v.last.Load() > 90 {
				server.Close()
				return
			}
		}
	}()
	link := "http://" + v.host + "/#" + v.token
	if *manual {
		fmt.Println(link)
	} else if openURL(link) != nil {
		notify("Could not open Vein Remote. Set a default web browser or run the viewer with --no-open in a terminal.")
		listener.Close()
		os.Exit(1)
	}
	if err := server.Serve(listener); err != http.ErrServerClosed {
		notify("Viewer stopped: " + err.Error())
		os.Exit(1)
	}
}
