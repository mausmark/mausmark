" Run from the repository root after building vim-helper.
source vim/plugin/mausmark.vim

function! s:Refresh() abort
  unlet! b:mausmark_levels
  MausmarkRefresh
  let start = reltime()
  while !exists('b:mausmark_levels') && reltimefloat(reltime(start)) < 5
    sleep 5m
  endwhile
  call assert_true(exists('b:mausmark_levels'), 'No snapshot applied')
endfunction

try
  for file in ['test/cases/mobydick.md', 'test/cases/mobydick-hard.md']
    execute 'edit ' . file
    call s:Refresh()
    call assert_equal(-1, foldclosed(1), 'Book title should stay open')
    let chapters = 0
    for line in range(1, line('$'))
      if getline(line) =~# '^## CHAPTER \d'
        call assert_equal(line, foldclosed(line))
        if chapters
          call assert_equal(line - 1, foldclosedend(previous))
        endif
        let previous = line
        let chapters += 1
      endif
    endfor
    call assert_equal(135, chapters)
    call cursor(5, 1)
    normal! zo
    call assert_equal(-1, foldclosed(6))
    call cursor(1, 1)
    call s:Refresh()
    call assert_equal(-1, foldclosed(6), 'Refresh should keep the chapter open')
    call cursor(5, 1)
    normal! zc
    call s:Refresh()
    call assert_equal(5, foldclosed(6))
  endfor
  call setline(5, '# CHAPTER 1')
  call s:Refresh()
  call assert_equal(1, foldlevel(5), 'Refresh should use unsaved edits')
  enew!
  highlight markdownH1 term=bold cterm=bold,underline ctermfg=3 gui=bold,italic guifg=#abc123
  highlight markdownCodeBlock gui=italic guifg=#345678
  highlight markdownUrl gui=italic,underline guifg=#765432
  call setline(1, ['# Heading', '', '[é](dest)', '', '    code'])
  call s:Refresh()
  call assert_equal('MausmarkH1', prop_list(1)[0].type)
  let style = hlget('MausmarkH1', 1)[0]
  call assert_equal('3', style.ctermfg)
  call assert_equal({'underline': v:true}, style.cterm)
  call assert_equal('#abc123', style.guifg)
  call assert_equal({}, get(style, 'gui', {}))
  call assert_equal({}, get(style, 'term', {}))
  call assert_equal({}, get(hlget('MausmarkCode', 1)[0], 'gui', {}))
  call assert_equal({'underline': v:true}, hlget('MausmarkUrl', 1)[0].gui)
  let url = prop_list(3)[0]
  call assert_equal(['MausmarkUrl', 6, 4], [url.type, url.col, url.length])
  call assert_equal('MausmarkCode', prop_list(5)[0].type)
  call assert_equal(1, foldlevel(1))
  call prop_type_add('ForeignProperty', {'bufnr': bufnr()})
  call prop_add(3, 1, {'type': 'ForeignProperty', 'length': 1})
  call setline(1, 'Plain text')
  call s:Refresh()
  call assert_equal([], prop_list(1))
  call assert_equal(0, foldlevel(1))
  call assert_equal(['ForeignProperty', 'MausmarkUrl'], map(prop_list(3), 'v:val.type'))
  edit! test/cases/mobydick.md
  call s:Refresh()
  let chapter = search('^## ', 'cw')
  normal! zo
  let applied = b:mausmark_tick
  let old_levels = b:mausmark_levels
  execute "normal! A appended é\<Esc>"
  call listener_flush()
  call assert_equal(applied, b:mausmark_tick)
  call assert_equal(strlen(getline(chapter)), prop_list(chapter)[0].length,
        \ 'Appended bytes should be highlighted before any parse reply')
  call setline(chapter, '## Intermediate heading')
  MausmarkRefresh
  call setline(chapter, '## Final heading')
  doautocmd TextChangedI
  sleep 50m
  call assert_equal(applied, b:mausmark_tick, 'Stale snapshot must not apply during debounce')
  let start = reltime()
  while b:mausmark_tick != b:changedtick && reltimefloat(reltime(start)) < 5
    sleep 10m
  endwhile
  call assert_equal(b:changedtick, b:mausmark_tick, 'Idle edit should refresh')
  call assert_true(old_levels is b:mausmark_levels, 'Text-only edit should reuse fold levels')
  call assert_equal(-1, foldclosed(chapter), 'Edited chapter should stay open')
  call assert_equal(strlen(getline(chapter)), prop_list(chapter)[0].length)
  enew!
  call setline(1, ['# Heading', '', '## Second', '', '## Third'])
  call s:Refresh()
  setlocal foldlevel=99
  let applied = b:mausmark_tick
  call cursor(1, 1)
  execute "normal! A\<CR>plain text\<Esc>"
  call listener_flush()
  call assert_equal([], prop_list(2), 'New paragraph must not inherit heading style')
  call assert_equal('MausmarkH1', prop_list(1)[0].type)
  normal! gg0x
  call listener_flush()
  call assert_equal([], prop_list(1), 'Removing the marker must clear style before idle')
  call cursor(4, 1)
  normal! 0x
  call listener_flush()
  call assert_equal('MausmarkH1', prop_list(4)[0].type, 'Removing one # must update rank')
  call assert_equal(applied, b:mausmark_tick)
catch
  call add(v:errors, v:exception . ' at ' . v:throwpoint)
endtry
if !empty(v:errors)
  call writefile(v:errors, '/dev/stderr')
  cquit 1
endif
qa!
