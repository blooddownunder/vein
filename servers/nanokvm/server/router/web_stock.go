//go:build !vein

package router

import (
	"os"
	"path/filepath"

	"NanoKVM-Server/webcache"
	"github.com/gin-gonic/contrib/static"
	"github.com/gin-gonic/gin"
)

func web(r *gin.Engine) {
	execPath, err := os.Executable()
	if err != nil {
		panic("invalid executable path")
	}
	webPath := filepath.Join(filepath.Dir(execPath), "web")
	r.Use(webcache.Headers(webPath))
	r.Use(static.Serve("/", static.LocalFile(webPath, true)))
}
