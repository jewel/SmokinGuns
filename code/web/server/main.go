// Smokin' Guns in the browser: serves the game to browsers, starts the game
// server when somebody comes to play, and passes packets between the two.
// See code/web/README.md.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unicode"

	"github.com/coder/websocket"
)

func env(name, fallback string) string {
	if v := os.Getenv(name); v != "" {
		return v
	}
	return fallback
}

type app struct {
	files      *files
	userHeader string // where a proxy tells who is asking, or "" when nobody does
	game       *game
}

func main() {
	log.SetFlags(0)
	addr := flag.String("addr", ":"+env("PORT", "8080"), "address to listen on")
	cfg := flag.String("cfg", env("SERVER_CFG", ""), "file with more settings for the game server")
	maps := flag.String("maps", env("MAPS", "br_*"), "maps to start on, one of them at random")
	userHeader := flag.String("user-header", env("USER_HEADER", ""),
		"request header with the player's email address or name, set by a proxy that signs people in.\n"+
			"Players are named after it, and nobody gets in without it")
	web := flag.String("web", env("WEB_DIR", ""), "directory with the browser build, instead of the one in this file")
	gameDir := flag.String("game", env("GAME_DIR", ""), "directory with the dedicated server, instead of the one in this file")
	flag.Parse()
	if flag.NArg() > 0 {
		flag.Usage()
		os.Exit(2)
	}

	if *cfg != "" {
		if _, err := os.Stat(*cfg); err != nil {
			log.Fatal(err)
		}
	}
	a := &app{files: &files{dir: *web}, userHeader: *userHeader}
	cleanUp := func() {}
	if *web == "" || *gameDir == "" {
		if *web != *gameDir {
			log.Fatal("-web and -game go together")
		}
		b, err := unpack()
		if err != nil {
			log.Fatal(err)
		}
		cleanUp = b.remove
		a.files, *gameDir = b.files, b.game
	}
	a.game = newGame(*gameDir, *cfg, *maps)

	mux := http.NewServeMux()
	mux.HandleFunc("GET /config.json", a.config)
	mux.HandleFunc("GET /play", a.play)
	mux.Handle("GET /", a.files)
	server := &http.Server{Handler: mux}

	listener, err := net.Listen("tcp", *addr)
	if err != nil {
		cleanUp()
		log.Fatal(err)
	}
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGTERM, syscall.SIGINT)
	defer stop()
	stopped := make(chan struct{})
	go func() {
		defer close(stopped)
		<-ctx.Done()
		log.Print("stopping")
		a.game.shutdown()
		timeout, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		server.Shutdown(timeout)
	}()

	for _, url := range addresses(listener.Addr().(*net.TCPAddr)) {
		log.Printf("play at %s", url)
	}
	if err := server.Serve(listener); !errors.Is(err, http.ErrServerClosed) {
		log.Print(err)
		stop()
	}
	<-stopped
	a.game.wait()
	cleanUp()
}

// addresses lists where people can open the game.
func addresses(addr *net.TCPAddr) []string {
	if !addr.IP.IsUnspecified() {
		return []string{"http://" + addr.String() + "/"}
	}
	urls := []string{fmt.Sprintf("http://localhost:%d/", addr.Port)}
	all, _ := net.InterfaceAddrs()
	for _, a := range all {
		if ip, ok := a.(*net.IPNet); ok && ip.IP.To4() != nil && !ip.IP.IsLoopback() {
			urls = append(urls, fmt.Sprintf("http://%s:%d/", ip.IP, addr.Port))
		}
	}
	return urls
}

// player gives the name of the person asking, or "" to let them pick one. It
// is false for whoever the proxy doesn't know.
func (a *app) player(r *http.Request) (string, bool) {
	if a.userHeader == "" {
		return "", true
	}
	name := playerName(r.Header.Get(a.userHeader))
	return name, name != ""
}

// playerName makes "Pat Smith" of pat.smith@example.com. It goes into the game
// server's console, so nothing but letters, digits and a few marks passes.
func playerName(user string) string {
	local, _, _ := strings.Cut(user, "@")
	local, _, _ = strings.Cut(local, "+")
	words := strings.FieldsFunc(local, func(r rune) bool {
		return r > unicode.MaxASCII || !unicode.IsLetter(r) && !unicode.IsDigit(r) && r != '-'
	})
	for i, w := range words {
		words[i] = strings.ToUpper(w[:1]) + w[1:]
	}
	name := strings.Join(words, " ")
	if len(name) > 31 { // MAX_NAME_LENGTH
		name = strings.TrimSpace(name[:31])
	}
	return name
}

func (a *app) config(w http.ResponseWriter, r *http.Request) {
	name, ok := a.player(r)
	if !ok {
		http.Error(w, "The game is for people who are signed in", http.StatusForbidden)
		return
	}
	// what the build is called: engine, pak, prefetch and intro
	data, err := os.ReadFile(filepath.Join(a.files.dir, "build.json"))
	config := map[string]any{}
	if err == nil {
		err = json.Unmarshal(data, &config)
	}
	if err != nil {
		log.Printf("config: %v", err)
		http.Error(w, "The build is incomplete", http.StatusInternalServerError)
		return
	}
	config["title"] = "Smokin' Guns"
	config["relay"] = "play"
	if name != "" {
		config["name"] = name
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	json.NewEncoder(w).Encode(config)
}

// files serves the browser build, with ranges, which the pak depends on. Names
// under build/ change with their contents.
type files struct {
	dir     string
	pak     *io.SectionReader // the pak, when it isn't a file in dir
	pakPath string            // where the page asks for it
}

func (f *files) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	name := path.Clean("/" + r.URL.Path)
	if strings.HasPrefix(name, "/build/") {
		w.Header().Set("Cache-Control", "private, max-age=31536000, immutable")
	} else {
		w.Header().Set("Cache-Control", "no-cache")
	}
	if f.pak != nil && name == f.pakPath {
		w.Header().Set("Content-Type", "application/octet-stream")
		http.ServeContent(w, r, "", time.Time{}, io.NewSectionReader(f.pak, 0, f.pak.Size()))
		return
	}
	file := filepath.Join(f.dir, filepath.FromSlash(name))
	if strings.Contains(r.Header.Get("Accept-Encoding"), "gzip") && r.Header.Get("Range") == "" {
		if zipped, err := os.Open(file + ".gz"); err == nil {
			defer zipped.Close()
			if info, err := zipped.Stat(); err == nil {
				switch filepath.Ext(file) {
				case ".js":
					w.Header().Set("Content-Type", "text/javascript; charset=utf-8")
				case ".json":
					w.Header().Set("Content-Type", "application/json")
				case ".wasm":
					w.Header().Set("Content-Type", "application/wasm")
				}
				w.Header().Set("Content-Encoding", "gzip")
				w.Header().Set("Vary", "Accept-Encoding")
				http.ServeContent(w, r, file, info.ModTime(), zipped)
				return
			}
		}
	}
	http.ServeFile(w, r, file)
}

func (a *app) play(w http.ResponseWriter, r *http.Request) {
	name, ok := a.player(r)
	if !ok {
		http.Error(w, "The game is for people who are signed in", http.StatusForbidden)
		return
	}
	// this refuses pages of other sites
	ws, err := websocket.Accept(w, r, nil)
	if err != nil {
		log.Printf("%s: %v", r.RemoteAddr, err)
		return
	}
	defer ws.CloseNow()
	who := name
	if who == "" {
		who, _, _ = net.SplitHostPort(r.RemoteAddr)
	}
	if err := a.game.relay(r.Context(), ws, name, who); err != nil {
		log.Printf("%s left: %v", who, err)
	}
}
