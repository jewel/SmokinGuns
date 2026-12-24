package main

import (
	"embed"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
)

// The release is a single file: this program with the browser build and the
// dedicated server embedded, and the game data appended as in the other
// releases. scripts/build-browser-server.sh puts it together.
//
//go:embed all:bundle
var embedded embed.FS

type bundle struct {
	files *files
	game  string
	dir   string
}

func (b *bundle) remove() { os.RemoveAll(b.dir) }

// unpack puts the small files in a temporary directory. The game data stays
// where it is, for the browsers and the dedicated server alike.
func unpack() (*bundle, error) {
	small, err := fs.Sub(embedded, "bundle")
	if err != nil {
		return nil, err
	}
	data, err := fs.ReadFile(small, "web/build.json")
	if err != nil {
		return nil, errors.New("this was built without the game in it; give -web and -game")
	}
	var build struct{ Pak string }
	if err := json.Unmarshal(data, &build); err != nil {
		return nil, err
	}

	// still this file when another one takes its name
	self := fmt.Sprintf("/proc/%d/exe", os.Getpid())
	exe, err := os.Open(self)
	if err != nil {
		return nil, err
	}
	pak, err := appendedPak(exe)
	if err != nil {
		return nil, err
	}

	dir, err := os.MkdirTemp("", "smokinguns-browser-server")
	if err != nil {
		return nil, err
	}
	b := &bundle{
		files: &files{dir: filepath.Join(dir, "web"), pak: pak, pakPath: "/" + build.Pak},
		game:  filepath.Join(dir, "game"),
		dir:   dir,
	}
	err = os.CopyFS(dir, small)
	if err == nil {
		// embedding forgets the modes
		err = os.Chmod(filepath.Join(b.game, "smokinguns_dedicated"), 0o755)
	}
	if err == nil {
		err = os.Symlink(self, filepath.Join(b.game, "smokinguns", "data.pk3"))
	}
	if err != nil {
		b.remove()
		return nil, err
	}
	return b, nil
}

// appendedPak finds the pak at the end of a file. A zip file ends with where
// its list of files is, counted from its own start.
func appendedPak(f *os.File) (*io.SectionReader, error) {
	const endSize = 22
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	end := make([]byte, endSize)
	if _, err := f.ReadAt(end, info.Size()-endSize); err != nil {
		return nil, err
	}
	if binary.LittleEndian.Uint32(end) != 0x06054b50 {
		return nil, errors.New("the game data is missing from the end of this file")
	}
	listSize := int64(binary.LittleEndian.Uint32(end[12:]))
	listStart := int64(binary.LittleEndian.Uint32(end[16:]))
	start := info.Size() - endSize - listSize - listStart
	if start < 0 {
		return nil, errors.New("the game data at the end of this file is damaged")
	}
	return io.NewSectionReader(f, start, info.Size()-start), nil
}
