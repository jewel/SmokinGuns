package main

import (
	"archive/zip"
	"bufio"
	"bytes"
	"context"
	_ "embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"math/rand/v2"
	"net"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/coder/websocket"
)

const (
	// how long the game goes on without anybody. The next game after that
	// starts with the original settings again.
	idle = 10 * time.Minute
	// the biggest packet the engine sends, MAX_MSGLEN
	maxPacket = 16384
)

// game is the dedicated server, which runs while somebody is playing.
type game struct {
	dir  string // where it is installed
	cfg  string // more settings
	maps string // pattern for the ones to start on

	mu      sync.Mutex
	current *process
	players map[*websocket.Conn]bool
	timer   *time.Timer
	closed  bool
	last    int64

	running sync.WaitGroup
}

type process struct {
	session string
	addr    string
	stdin   io.WriteCloser
	cmd     *exec.Cmd
	exited  chan struct{}
}

func newGame(dir, cfg, maps string) *game {
	return &game{dir: dir, cfg: cfg, maps: maps, players: map[*websocket.Conn]bool{}}
}

//go:embed server.cfg
var serverCfg string

var errStopping = errors.New("restarting")

// join counts a player in, starting the server for the first.
func (g *game) join(ws *websocket.Conn) (*process, error) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if g.closed {
		return nil, errStopping
	}
	if g.timer != nil {
		g.timer.Stop()
		g.timer = nil
	}
	if g.current == nil {
		p, err := g.start()
		if err != nil {
			return nil, err
		}
		g.current = p
	}
	g.players[ws] = true
	return g.current, nil
}

func (g *game) leave(ws *websocket.Conn) {
	g.mu.Lock()
	defer g.mu.Unlock()
	delete(g.players, ws)
	if len(g.players) == 0 && g.current != nil && !g.closed {
		p := g.current
		g.timer = time.AfterFunc(idle, func() {
			g.mu.Lock()
			defer g.mu.Unlock()
			if len(g.players) == 0 && g.current == p {
				log.Print("nobody is playing, stopping the game server")
				p.cmd.Process.Signal(syscall.SIGTERM)
				g.current = nil
			}
		})
	}
}

// randomMap picks one of the maps in the game data that match the pattern.
func randomMap(pak, pattern string) (string, error) {
	files, err := zip.OpenReader(pak)
	if err != nil {
		return "", err
	}
	defer files.Close()
	var maps []string
	for _, f := range files.File {
		if ok, _ := path.Match("maps/"+pattern+".bsp", strings.ToLower(f.Name)); ok {
			maps = append(maps, strings.TrimSuffix(path.Base(strings.ToLower(f.Name)), ".bsp"))
		}
	}
	if len(maps) == 0 {
		return "", fmt.Errorf("no map is called %q", pattern)
	}
	return maps[rand.IntN(len(maps))], nil
}

// freeAddr gives an address nobody uses, so that this gets along with other
// game servers on the machine.
func freeAddr() (string, error) {
	c, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		return "", err
	}
	defer c.Close()
	return c.LocalAddr().String(), nil
}

func (g *game) start() (*process, error) {
	addr, err := freeAddr()
	if err != nil {
		return nil, err
	}
	host, port, _ := net.SplitHostPort(addr)
	dir, err := filepath.Abs(g.dir)
	if err != nil {
		return nil, err
	}
	startMap, err := randomMap(filepath.Join(dir, "smokinguns", "data.pk3"), g.maps)
	if err != nil {
		return nil, err
	}
	settings := serverCfg
	if g.cfg != "" {
		more, err := os.ReadFile(g.cfg)
		if err != nil {
			return nil, err
		}
		settings += "\n" + string(more)
	}
	// it keeps some settings in its home, but every game starts out the same
	home, err := os.MkdirTemp("", "smokinguns")
	if err != nil {
		return nil, err
	}
	cfgDir := filepath.Join(home, ".config", "SmokinGuns", "smokinguns")
	if err = os.MkdirAll(cfgDir, 0o755); err == nil {
		err = os.WriteFile(filepath.Join(cfgDir, "browser-server.cfg"), []byte(settings), 0o644)
	}
	if err != nil {
		os.RemoveAll(home)
		return nil, err
	}
	cmd := exec.Command(filepath.Join(dir, "smokinguns_dedicated"),
		"+set", "fs_basepath", dir,
		"+set", "dedicated", "1",
		"+set", "net_enabled", "1",
		"+set", "net_ip", host,
		"+set", "net_port", port,
		"+set", "vm_game", "0", // the native module
		"+exec", "browser-server.cfg",
		"+map", startMap)
	cmd.Env = append(os.Environ(), "HOME="+home, "XDG_CONFIG_HOME=", "XDG_DATA_HOME=", "XDG_STATE_HOME=")
	stdin, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	output, err := cmd.StdoutPipe()
	if err != nil {
		return nil, err
	}
	cmd.Stderr = cmd.Stdout
	if err := cmd.Start(); err != nil {
		os.RemoveAll(home)
		return nil, err
	}

	g.last = max(g.last+1, time.Now().UnixMilli())
	p := &process{session: fmt.Sprint(g.last), addr: addr, stdin: stdin, cmd: cmd, exited: make(chan struct{})}
	log.Printf("started the game server, pid %d", cmd.Process.Pid)
	g.running.Add(1)
	go func() {
		defer g.running.Done()
		lines := bufio.NewScanner(output)
		for lines.Scan() {
			log.Printf("game: %s", lines.Text())
		}
		log.Printf("the game server stopped: %v", cmd.Wait())
		os.RemoveAll(home)
		close(p.exited)
		g.mu.Lock()
		if g.current == p {
			g.current = nil
		}
		g.mu.Unlock()
	}()
	return p, nil
}

func (g *game) shutdown() {
	g.mu.Lock()
	g.closed = true
	for ws := range g.players {
		// the page connects again by itself
		go ws.Close(websocket.StatusServiceRestart, "restarting")
	}
	if g.current != nil {
		g.current.cmd.Process.Signal(syscall.SIGTERM)
	}
	g.mu.Unlock()
}

func (g *game) wait() { g.running.Wait() }

// relay passes on packets until either side is done. Without a name the player
// goes by whatever they like; who is for the log.
func (g *game) relay(ctx context.Context, ws *websocket.Conn, name, who string) error {
	p, err := g.join(ws)
	if err != nil {
		ws.Close(websocket.StatusServiceRestart, err.Error())
		return err
	}
	defer g.leave(ws)

	udp, err := net.Dial("udp", p.addr)
	if err != nil {
		return err
	}
	defer udp.Close()
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()

	current, err := waitUntilUp(ctx, udp, p)
	if err != nil {
		ws.Close(websocket.StatusTryAgainLater, "the game server didn't start")
		return err
	}

	// the server takes the player's name from us, not from them
	if name != "" {
		fmt.Fprintf(p.stdin, "lockname %s \"%s\"\n", udp.LocalAddr(), name)
	}
	defer fmt.Fprintf(p.stdin, "lockname %s\n", udp.LocalAddr())
	log.Printf("%s opened the game, on %s", who, udp.LocalAddr())

	hello, _ := json.Marshal(map[string]string{"session": p.session, "map": current})
	if err := ws.Write(ctx, websocket.MessageText, hello); err != nil {
		return err
	}

	go func() {
		select {
		case <-p.exited:
			ws.Close(websocket.StatusServiceRestart, "the game server stopped")
			cancel()
		case <-ctx.Done():
		}
	}()
	go g.toBrowser(ctx, cancel, udp, ws)

	ws.SetReadLimit(maxPacket + 1)
	for {
		kind, packet, err := ws.Read(ctx)
		if err != nil {
			if s := websocket.CloseStatus(err); s == websocket.StatusGoingAway || s == websocket.StatusNormalClosure || s == websocket.StatusNoStatusRcvd {
				err = errors.New("closed the page")
			}
			return err
		}
		if kind == websocket.MessageBinary {
			udp.Write(packet)
		}
	}
}

// toBrowser sends what the game server says. On a slow line packets have to be
// dropped here, as they would be with UDP, or the player falls ever further
// behind.
func (g *game) toBrowser(ctx context.Context, cancel func(), udp net.Conn, ws *websocket.Conn) {
	defer cancel()
	queue := make(chan []byte, 32)
	go func() {
		defer close(queue)
		buf := make([]byte, 65536)
		for {
			n, err := udp.Read(buf)
			if errors.Is(err, syscall.ECONNREFUSED) {
				continue // the server is going away; exited tells
			}
			if err != nil {
				return
			}
			select {
			case queue <- bytes.Clone(buf[:n]):
			default:
			}
		}
	}()
	for packet := range queue {
		timeout, done := context.WithTimeout(ctx, 30*time.Second)
		err := ws.Write(timeout, websocket.MessageBinary, packet)
		done()
		if err != nil {
			return
		}
	}
}

// waitUntilUp asks the server for its status until it gives it, and returns
// the map it is on.
func waitUntilUp(ctx context.Context, udp net.Conn, p *process) (string, error) {
	const prefix = "\xff\xff\xff\xff"
	buf := make([]byte, 65536)
	for deadline := time.Now().Add(60 * time.Second); time.Now().Before(deadline); {
		select {
		case <-ctx.Done():
			return "", ctx.Err()
		case <-p.exited:
			return "", errors.New("the game server stopped while starting")
		default:
		}
		udp.Write([]byte(prefix + "getinfo web"))
		udp.SetReadDeadline(time.Now().Add(250 * time.Millisecond))
		n, err := udp.Read(buf)
		if err != nil {
			if errors.Is(err, syscall.ECONNREFUSED) {
				time.Sleep(100 * time.Millisecond)
			}
			continue
		}
		answer, ok := strings.CutPrefix(string(buf[:n]), prefix+"infoResponse\n\\")
		if !ok {
			continue
		}
		udp.SetReadDeadline(time.Time{})
		fields := strings.Split(answer, "\\")
		for i := 0; i+1 < len(fields); i += 2 {
			if fields[i] == "mapname" {
				return fields[i+1], nil
			}
		}
		return "", nil
	}
	return "", errors.New("the game server doesn't answer")
}
