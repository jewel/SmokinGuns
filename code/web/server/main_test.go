package main

import (
	"archive/zip"
	"bytes"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestPlayerName(t *testing.T) {
	for email, want := range map[string]string{
		"pat.smith@example.com":                  "Pat Smith",
		"pat@example.com":                        "Pat",
		"sam.o-neil+x@example.com":               "Sam O-neil",
		`a";quit;"b@example.com`:                 "A Quit B",
		"^1red\n@example.com":                    "1red",
		"é@example.com":                          "",
		"":                                       "",
		strings.Repeat("a", 40) + "@example.com": "A" + strings.Repeat("a", 30),
	} {
		if got := playerName(email); got != want {
			t.Errorf("%q: got %q, want %q", email, got, want)
		}
	}
}

func testApp(t *testing.T) *app {
	web := t.TempDir()
	os.Mkdir(filepath.Join(web, "build"), 0o755)
	for name, text := range map[string]string{
		"build.json":     `{"engine": "build/e.js"}`,
		"build/data.pk3": "0123456789",
		"build/e.js":     "plain",
		"build/e.js.gz":  "zipped",
	} {
		if err := os.WriteFile(filepath.Join(web, name), []byte(text), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	return &app{files: &files{dir: web}, userHeader: "X-User-Email", game: newGame(t.TempDir(), "", "br_*")}
}

func TestFiles(t *testing.T) {
	a := testApp(t)
	for _, c := range []struct {
		path, rng, encoding string
		status              int
		body                string
	}{
		{"/build/data.pk3", "bytes=2-4", "gzip", 206, "234"},
		{"/build/data.pk3", "bytes=-3", "", 206, "789"},
		{"/build/e.js", "", "gzip, br", 200, "zipped"},
		{"/build/e.js", "", "", 200, "plain"},
		{"/../game.go", "", "", 400, ""},
	} {
		r := httptest.NewRequest("GET", "/", nil)
		r.URL.Path = c.path
		r.Header.Set("Range", c.rng)
		r.Header.Set("Accept-Encoding", c.encoding)
		w := httptest.NewRecorder()
		a.files.ServeHTTP(w, r)
		if w.Code != c.status || c.body != "" && w.Body.String() != c.body {
			t.Errorf("%s %s: %d %q", c.path, c.rng, w.Code, w.Body)
		}
	}
}

func TestWhoMayPlay(t *testing.T) {
	a := testApp(t)
	open := testApp(t)
	open.userHeader = ""
	for _, c := range []struct {
		name    string
		handler http.HandlerFunc
		user    string
		origin  string
		status  int
	}{
		{"signed in", a.config, "a@example.com", "", 200},
		{"unknown", a.config, "", "", 403},
		{"unknown plays", a.play, "", "https://guns.example.com", 403},
		{"other site", a.play, "a@example.com", "https://evil.example", 403},
		{"no sign-in", open.config, "", "", 200},
		{"no sign-in, other site", open.play, "", "https://evil.example", 403},
	} {
		r := httptest.NewRequest("GET", "https://guns.example.com/", nil)
		for k, v := range map[string]string{"X-User-Email": c.user, "Origin": c.origin, "Connection": "Upgrade",
			"Upgrade": "websocket", "Sec-WebSocket-Version": "13", "Sec-WebSocket-Key": "AAAAAAAAAAAAAAAAAAAAAA=="} {
			if v != "" {
				r.Header.Set(k, v)
			}
		}
		w := httptest.NewRecorder()
		c.handler(w, r)
		if w.Code != c.status {
			t.Errorf("%s: got %d, want %d", c.name, w.Code, c.status)
		}
	}
}

func TestAppendedPak(t *testing.T) {
	var pak bytes.Buffer
	z := zip.NewWriter(&pak)
	w, _ := z.Create("maps/br_one.bsp")
	w.Write([]byte("a map"))
	z.Close()
	name := filepath.Join(t.TempDir(), "server")
	if err := os.WriteFile(name, append([]byte("a program"), pak.Bytes()...), 0o644); err != nil {
		t.Fatal(err)
	}
	f, err := os.Open(name)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	section, err := appendedPak(f)
	if err != nil {
		t.Fatal(err)
	}
	if got, _ := io.ReadAll(section); !bytes.Equal(got, pak.Bytes()) {
		t.Errorf("got %d bytes, want %d", len(got), pak.Len())
	}
	// the game server's maps are read from the same file
	if got, err := randomMap(name, "br_*"); got != "br_one" || err != nil {
		t.Errorf("got %q, %v", got, err)
	}
	a := &files{pak: section, pakPath: "/build/data.pk3"}
	r := httptest.NewRequest("GET", "/build/data.pk3", nil)
	r.Header.Set("Range", "bytes=0-3")
	answer := httptest.NewRecorder()
	a.ServeHTTP(answer, r)
	if answer.Code != 206 || answer.Body.String() != "PK\x03\x04" {
		t.Errorf("got %d %q", answer.Code, answer.Body)
	}
}

func TestRandomMap(t *testing.T) {
	pak := filepath.Join(t.TempDir(), "data.pk3")
	f, err := os.Create(pak)
	if err != nil {
		t.Fatal(err)
	}
	z := zip.NewWriter(f)
	for _, name := range []string{"maps/br_one.bsp", "maps/br_two.bsp", "maps/br_two.aas", "maps/dm_three.bsp"} {
		z.Create(name)
	}
	z.Close()
	f.Close()

	seen := map[string]bool{}
	for range 200 {
		name, err := randomMap(pak, "br_*")
		if err != nil {
			t.Fatal(err)
		}
		seen[name] = true
	}
	if len(seen) != 2 || !seen["br_one"] || !seen["br_two"] {
		t.Errorf("got %v", seen)
	}
}
