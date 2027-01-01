package dev.nxnative.android.play;

import dev.nxnative.android.formats.Frontend;
import dev.nxnative.android.formats.Nsp;
import dev.nxnative.android.formats.Nup;

import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** The files of one kind of a game's own web pages in its package (Nsp.PAGES), as {@link WebPage} serves them. Without Android, so that JVM tests run it */
final class PageFiles {
    private static final int WIDTH = 1280;   // of the console's screen, which pages are laid out for
    // ponytail: a file of a page is read whole; stream it when a game with longer films than this turns up
    private static final long LARGEST = 64L << 20;

    private final Nup nup; private final Nup.Pkg pkg; private final String root, htdocs;

    private PageFiles(Nup nup, Nup.Pkg pkg, String root, String htdocs) { this.nup = nup; this.pkg = pkg; this.root = root; this.htdocs = htdocs; }

    /** kind and path as the game gives them; null when the package has no such page */
    static PageFiles of(String romfsSpec, int kind, String path) throws IOException {
        Nup.Ref r = romfsSpec == null ? null : Nup.parse(romfsSpec);
        if (r == null || kind < 1 || kind > Nsp.PAGES.length) return null;
        Nup n = Nup.open(new java.io.File(r.path));
        Nup.Pkg p = n.resolve(r.selector);
        // Match WebPage's Uri.getPath() for the first request as well. An escaped ? or # belongs to the file name.
        path = Frontend.decode(path.split("[?#]", 2)[0]);
        int end = path.indexOf(".htdocs/");
        PageFiles t = p == null ? null : new PageFiles(n, p, Nsp.PAGES[kind - 1] + (kind == 1 ? "/html-document/" : "/"), end < 0 ? "" : path.substring(0, end + 8));
        return t != null && t.file(path) != null ? t : null;
    }

    /** The file an address names, from the content's root or from the page's own .htdocs folder; null when there is none */
    Nup.Node file(String path) throws IOException {
        while (path.startsWith("/")) path = path.substring(1);
        for (String part : path.split("/")) if (part.equals("..") || part.equals(".")) return null;
        Nup.Node f = path.isEmpty() ? null : nup.lookup(pkg, root + path);
        if ((f == null || f.dir) && !path.isEmpty()) f = nup.lookup(pkg, root + htdocs + path);
        return f == null || f.dir ? null : f;
    }

    byte[] read(Nup.Node f) throws IOException {
        if (f.size > LARGEST) throw new IOException(f.name + " is " + (f.size >> 20) + " MiB, more than a page's file may have");
        return nup.read(f, -1);
    }

    /** Puts the console's part of a page in front of its own scripts. In the head, as anything before the doctype changes how a page is laid out */
    static byte[] withShim(byte[] html) {
        String s = new String(html, StandardCharsets.ISO_8859_1);   // one character a byte, whatever the page's encoding is: the shim is ASCII
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("<head(\\s[^>]*)?>|<html(\\s[^>]*)?>(?!\\s*<head)|<!doctype[^>]*>(?!\\s*(<!--.*?-->\\s*)*<html)",
                java.util.regex.Pattern.CASE_INSENSITIVE | java.util.regex.Pattern.DOTALL).matcher(s);
        int at = m.find() ? m.end() : 0;
        return (s.substring(0, at) + "<script>" + SHIM + "</script>" + s.substring(at)).getBytes(StandardCharsets.ISO_8859_1);
    }

    // window.nx: SwitchBrew documents sendMessage and addEventListener, for a game that talks with its page (WebSession, which this host closes at once). Pages may use more
    // of it: any other name can be called, does nothing and is logged once, so a page's script goes on. The arrow keys move between links as the console's do, unless the page handles them itself
    static final String SHIM = "(function(){delete window.RTCPeerConnection;delete window.webkitRTCPeerConnection;var said={};"   // the one way to the internet that WebPage does not see
            + "function any(name){return new Proxy(function(){},{get:function(t,k){return typeof k==='symbol'||k==='then'?undefined:any(name+'.'+k)},set:function(){return true},"
            + "apply:function(){if(!said[name]){said[name]=1;console.error('not answered: '+name)}}})}"
            // A page that ends itself (nxnative web_apple.m, MIT: close() is exit reason 4, nx.endApplet() is 0). WebPage takes the prompt, once per page
            + "var ended=false;function end(why){if(!ended){ended=true;window.prompt('nx.end',why)}}window.close=function(){end('4')};"
            + "var own={endApplet:function(){end('0')},sendMessage:function(){return false},addEventListener:function(){},removeEventListener:function(){}};"
            + "window.nx=new Proxy(own,{get:function(t,k){return k in t||typeof k==='symbol'?t[k]:any('nx.'+k)}});"
            + "function wide(){var m=document.querySelectorAll('meta[name=viewport]');for(var i=0;i<m.length;i++)m[i].content='width=" + WIDTH + "';"
            + "if(!m.length&&document.head){var n=document.createElement('meta');n.name='viewport';n.content='width=" + WIDTH + "';document.head.appendChild(n)}}"
            + "wide();document.addEventListener('DOMContentLoaded',wide);"
            + "window.addEventListener('keydown',function(e){var d={ArrowLeft:[-1,0],ArrowRight:[1,0],ArrowUp:[0,-1],ArrowDown:[0,1]}[e.key];"
            + "if(!d||e.defaultPrevented||/^(input|textarea|select|video|audio)$/i.test(e.target.tagName||''))return;"
            + "var a=document.activeElement,r=a&&a!==document.body?a.getBoundingClientRect():null,on=r&&r.bottom>0&&r.top<innerHeight;if(!on)r=null;var x=r?(r.left+r.right)/2:0,y=r?(r.top+r.bottom)/2:0,best=null,far=1e9;"
            + "document.querySelectorAll('a[href],button,input,select,textarea,video[controls],[tabindex]').forEach(function(l){if(l===a||l.disabled||l.tabIndex<0)return;"
            + "var q=l.getBoundingClientRect();if(!q.width||!q.height)return;var u=(q.left+q.right)/2-x,v=(q.top+q.bottom)/2-y,f=u*d[0]+v*d[1],s=Math.abs(u*d[1])+Math.abs(v*d[0]);"
            + "if(on&&f<=1||q.bottom<-120||q.top>innerHeight+120)return;var w=on?f+2*s:Math.abs(u)+Math.abs(v);if(w<far){far=w;best=l}});"
            + "e.preventDefault();if(best){best.focus();best.scrollIntoView({block:'nearest'})}else window.scrollBy(d[0]*120,d[1]*120)})})();";
}
