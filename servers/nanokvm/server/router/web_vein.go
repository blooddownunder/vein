//go:build vein

package router

import (
	"embed"
	"io/fs"
	"net/http"
	"os"
	"path/filepath"
	"strings"

	"NanoKVM-Server/webcache"
	"github.com/gin-gonic/gin"
)

// Embed the matching UI in the overlay binary. The stock web tree stays
// intact for rollback. scripts/vein-web.sh populates this directory.
//
//go:embed veinweb/index.html all:veinweb/assets veinweb/sipeed.ico
var site embed.FS

func web(r *gin.Engine) {
	root, err := fs.Sub(site, "veinweb")
	if err != nil {
		panic(err)
	}
	files := http.FileServerFS(root)
	// S95nanokvm can replace the site's icon with the board owner's logo.
	var logo string
	if exe, err := os.Executable(); err == nil {
		icon := filepath.Join(filepath.Dir(exe), "web", "sipeed.ico")
		if info, err := os.Stat(icon); err == nil && info.Mode().IsRegular() {
			logo = icon
		}
	}
	r.Use(webcache.HeadersFS(root))
	r.Use(func(c *gin.Context) {
		if c.Request.Method != http.MethodGet && c.Request.Method != http.MethodHead {
			return
		}
		name := strings.TrimPrefix(c.Request.URL.Path, "/")
		if name == "sipeed.ico" && logo != "" {
			c.File(logo)
			c.Abort()
			return
		}
		if name != "" {
			if info, err := fs.Stat(root, name); err != nil || !info.Mode().IsRegular() {
				return
			}
		}
		files.ServeHTTP(c.Writer, c.Request)
		c.Abort()
	})
}
