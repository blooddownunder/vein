package main

import (
	"bytes"
	"context"
	"errors"
	"time"

	"github.com/gorilla/websocket"
)

type request struct {
	dial     context.Context
	Action   string  `json:"action"`
	ID       string  `json:"id"`
	Name     string  `json:"name"`
	Address  string  `json:"address"`
	Previous string  `json:"previous"`
	Link     string  `json:"link"`
	Review   int     `json:"review"`
	Intent   string  `json:"intent"`
	Events   []event `json:"events"`
}

type message map[string]any

type browser struct {
	*websocket.Conn
	library
	commands <-chan request
}

func (c *browser) tell(m message) error {
	c.SetWriteDeadline(time.Now().Add(3 * time.Second))
	return c.WriteJSON(m)
}

func (c *browser) run() {
	var reviewed device
	var nearbyResult, updateResult chan message
	refresh := true
	for {
		if refresh {
			rows, err := c.list()
			if err != nil {
				c.tell(message{"error": err.Error()})
				return
			}
			if c.tell(message{"displays": rows, "version": release}) != nil {
				return
			}
			refresh = false
		}
		var r request
		var ok bool
		select {
		case r, ok = <-c.commands:
			if !ok {
				return
			}
		case m := <-nearbyResult:
			nearbyResult = nil
			if c.tell(m) != nil {
				return
			}
			continue
		case m := <-updateResult:
			updateResult = nil
			if c.tell(m) != nil {
				return
			}
			continue
		}
		var d device
		var err error
		switch r.Action {
		case "edit":
			err = c.edit(r.ID, r.Previous, r.Name, r.Address)
			answer := message{"edited": r.ID}
			if err != nil {
				answer["error"] = err.Error()
			}
			if c.tell(answer) != nil {
				return
			}
			refresh = true
			continue
		case "forget":
			err = c.forget(r.ID)
			refresh = true
		case "preview":
			reviewed, err = parseLink(r.Link)
			if err == nil {
				c.tell(message{"preview": reviewed.display, "review": r.Review})
			} else {
				c.tell(message{"error": err.Error(), "review": r.Review})
				continue
			}
		case "cancel":
			reviewed = device{}
		case "pair", "connect":
			if r.Action == "pair" {
				// Connect only to the exact endpoint and credential just shown.
				d, reviewed = reviewed, device{}
				if r.ID == "" || d.ID != r.ID || r.Intent == "take" {
					err = badLink
				} else {
					d, err = c.enroll(d)
				}
			} else {
				d, err = c.read(r.ID)
				if err == nil && d.Address != r.Address {
					err = changed
				}
			}
			if err == nil {
				err = c.connect(r.dial, d, r.Intent)
				if err != nil && r.dial.Err() != nil {
					err = c.tell(message{"state": "closed"})
				}
			}
			refresh = true
		case "nearby":
			if nearbyResult == nil {
				nearbyResult = make(chan message, 1)
				go func(result chan message) { result <- message{"nearby": discover()} }(nearbyResult)
			}
		case "update":
			if updateResult == nil {
				updateResult = make(chan message, 1)
				go func(result chan message) { result <- message{"update": checkUpdate()} }(updateResult)
			}
		default:
			// A key-up or Disconnect can cross a server-side disconnect.
			continue
		}
		if err != nil && c.tell(message{"error": err.Error()}) != nil {
			return
		}
	}
}

func (c *browser) connect(dial context.Context, d device, intent string) error {
	if err := c.tell(message{"connecting": d.display}); err != nil {
		return err
	}
	w, err := dialDisplay(dial, d, intent)
	if err != nil {
		return err
	}
	conn := w.conn
	defer conn.Close()
	defer func() {
		for i := 0; i < 3; i++ {
			w.send(bye, nil)
		}
	}()
	done := make(chan struct{})
	defer close(done)
	type datagram struct {
		data [1501]byte
		n    int
	}
	packets := make(chan datagram, 256)
	go func() {
		defer close(packets)
		var p datagram
		for {
			n, err := conn.Read(p.data[:])
			if err != nil {
				return
			}
			p.n = n
			select {
			case packets <- p:
			case <-done:
				return
			}
		}
	}()

	// Batch tiles into one browser message per few milliseconds. Bound the
	// backlog: never ACK a complete screen and silently discard its pixels.
	out := make([]byte, 0, 65536)
	flush := func() error {
		if len(out) == 0 {
			return nil
		}
		c.SetWriteDeadline(time.Now().Add(2 * time.Second))
		err := c.WriteMessage(websocket.BinaryMessage, out)
		out = out[:0]
		return err
	}
	tick := time.NewTicker(5 * time.Millisecond)
	defer tick.Stop()
	last, reported := time.Now(), time.Now()
	f := feedback{base: 1}
	var keys controls
	allowed, control := false, false
	pending := 0
	for {
		select {
		case cmd, ok := <-c.commands:
			if !ok || cmd.Action == "disconnect" {
				c.tell(message{"state": "closed"})
				return nil
			}
			if cmd.Action == "keyframe" && allowed && d.HDMI {
				w.send(requestIDR, nil)
			}
			if cmd.Action != "input" || !control || len(cmd.Events) > 64 {
				continue
			}
			if len(keys.pending)+len(cmd.Events) > 2048 {
				return errors.New("Input stopped responding. Reconnect to release held keys.")
			}
			keys.pending = append(keys.pending, cmd.Events...)
			keys.flush(w)
		case now := <-tick.C:
			if now.Sub(last) > 4*time.Second {
				return lost
			}
			if now.Sub(keys.sent) >= 20*time.Millisecond {
				keys.flush(w)
			}
			if err := flush(); err != nil {
				return err
			}
			if pending > 0 || now.Sub(reported) >= 250*time.Millisecond {
				f.report(w)
				reported, pending = now, 0
			}
		case packet, ok := <-packets:
			if !ok {
				return lost
			}
			b := packet.data[:packet.n]
			body, ok := w.open(b)
			if !ok {
				continue
			}
			kind, number := b[0], le.Uint64(b[8:])
			if kind == tiles && (f.modeID == 0 || number < f.modeNumber) {
				continue
			}
			if number == 0 {
				if !w.managed || kind != access || len(body) != 20 {
					continue
				}
			} else if !f.note(number, le.Uint16(b[2:])) {
				continue
			}
			last = time.Now()
			if !allowed && !w.managed || w.managed && kind == access && len(body) == 20 {
				state, version := uint32(1), "legacy"
				if w.managed {
					state, version = le.Uint32(body), string(bytes.TrimRight(body[4:], "\x00"))
				}
				if state < 1 || state > 6 {
					continue
				}
				if !allowed && state <= 5 {
					if err := c.confirmed(d); err != nil {
						return err
					}
					d.Pending, d.Invite = false, ""
				}
				if state >= 3 {
					return c.tell(message{"state": []string{"", "", "", "busy", "full", "moved", "revoked"}[state]})
				}
				if !allowed {
					allowed, control = true, state == 1 && !d.View && intent != "watch"
					if err := c.tell(message{"state": "connected", "control": control, "server": version}); err != nil {
						return err
					}
				}
			}
			switch kind {
			case mode:
				if len(body) != 12 || number < f.modeNumber || le.Uint32(body) == f.modeID {
					continue
				}
				f.modeID, f.modeNumber = le.Uint32(body), number
			case cursor:
				if len(body) != 1036 {
					continue
				}
				id, offset := le.Uint32(body), le.Uint16(body[8:])
				if offset >= 16384 || offset%1024 != 0 || f.cursorID == id ||
					(f.pendingID != 0 && int32(id-f.pendingID) < 0) {
					continue
				}
				if id != f.pendingID {
					f.parts, f.pendingID = 0, id
				}
				f.parts |= 1 << (offset / 1024)
				if f.parts == 0xffff || le.Uint16(body[10:]) == 0 {
					f.cursorID = id
				}
			case inputAck:
				if len(body) == 4 {
					keys.confirm(le.Uint32(body))
				}
			case tiles, position, video, frame:
			default:
				pending++
				continue
			}
			if kind != inputAck && kind != frame {
				out = le.AppendUint16(out, uint16(len(body)+9))
				out = append(out, kind)
				out = le.AppendUint64(out, number)
				out = append(out, body...)
			}
			pending++
			if pending >= 64 || kind == frame || len(out) >= 64000 {
				if err := flush(); err != nil {
					return err
				}
				f.report(w)
				reported, pending = last, 0
			}
		}
	}
}
