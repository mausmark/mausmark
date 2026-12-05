# Mausmark for Vim

Fold Markdown sections by heading and highlight headings, code blocks, and
link destinations in plain Vim. The plugin uses a native Mausmark helper;
it needs neither Node.js nor Tree-sitter.

## Try it without installing

From the root of the Mausmark checkout, build the helper and open the
included Moby-Dick fixture:

```sh
./build.sh vim-helper
vim -Nu NONE -S vim/plugin/mausmark.vim +'MausmarkRefresh' test/cases/mobydick.md
```

The book title stays open and the chapters start closed. Move to a chapter
heading and press `zo` to open it; press `zc` inside the chapter to close it.
Omit `-Nu NONE` to try it with your own vimrc and colorscheme.

## Use it from your vimrc

1. Keep the checkout and build `mausmark_vim` with the command above. The
   plugin finds the executable relative to its script, so you can open Vim
   from any directory.
2. Add the checkout's **`vim` subdirectory** to `~/.vimrc`, substituting
   your actual path:

   ```vim
   execute 'set runtimepath+=' . fnameescape('/absolute/path/to/mausmark/vim')
   ```

3. Restart Vim, open a Markdown file, and run `:MausmarkRefresh` once.
   This enables the plugin for that buffer. Subsequent edits refresh after
   a 300 ms typing pause; run the command again for an immediate refresh.

If you want activation for every Markdown buffer, also add this to your vimrc:

```vim
filetype on
augroup mausmark_markdown
  autocmd!
  autocmd FileType markdown MausmarkRefresh
augroup END
```

Use a Vim build with `+job`, `+channel`, `+timers`, and `+folding` (tested
with Vim 9.1). Highlighting also uses `+textprop`, `prop_add_list()`, and
`hlset()`. It follows Vim's Markdown colors without applying bold or italic.

After updating the checkout, rebuild the helper and restart Vim so the
plugin and executable use the same protocol. If the command is missing,
check `:scriptnames` for `vim/plugin/mausmark.vim`; if the helper fails to
start, check `:messages`. See [the developer guide](../DEVELOPING.md#native-vim-helper)
for the protocol and regression test.
