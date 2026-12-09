if exists('g:loaded_mausmark')
  finish
endif
let g:loaded_mausmark = 1
let s:helper = expand('<sfile>:p:h:h:h') . '/mausmark_vim'
let s:inflight = {}
let s:headings = map(range(1, 6), '"MausmarkH" . v:val')
let s:groups = s:headings + ['MausmarkCode', 'MausmarkUrl']

" Copy rather than link: a colorscheme can put bold/italic on the link target.
function! s:Style(name, source, fallback) abort
  let style = get(hlget(hlexists(a:source) ? a:source : a:fallback, 1), 0, {})
  call filter(style, 'index(["ctermfg","ctermbg","ctermul","guifg","guibg","guisp","term","cterm","gui"], v:key) >= 0')
  for mode in ['term', 'cterm', 'gui']
    if has_key(style, mode)
      call filter(style[mode], 'v:key !=# "bold" && v:key !=# "italic"')
    endif
  endfor
  let style.name = a:name
  call hlset([{'name': a:name, 'cleared': v:true}, style])
endfunction

function! s:Styles() abort
  for rank in range(1, 6)
    call s:Style('MausmarkH' . rank, 'markdownH' . rank, 'Title')
  endfor
  call s:Style('MausmarkCode', 'markdownCodeBlock', 'Normal')
  call s:Style('MausmarkUrl', 'markdownUrl', 'Float')
endfunction

augroup mausmark_styles
  autocmd!
  autocmd ColorScheme * if exists('*hlset') | call s:Styles() | endif
augroup END

function! s:Highlights(buffer, batches) abort
  call s:Styles()
  for group in s:groups
    if empty(prop_type_get(group, {'bufnr': a:buffer}))
      call prop_type_add(group, {'bufnr': a:buffer, 'highlight': group, 'combine': 0,
            \ 'start_incl': index(s:headings, group) >= 0})
    endif
  endfor
  call prop_remove({'bufnr': a:buffer, 'types': s:groups, 'all': 1})
  for i in range(len(s:groups))
    if !empty(a:batches[i])
      let ranges = map(split(a:batches[i]), 'split(v:val, ",")')
      call prop_add_list({'bufnr': a:buffer, 'type': s:groups[i]}, ranges)
    endif
  endfor
endfunction

function! s:Error(channel, message) abort
  echohl ErrorMsg
  echomsg 'Mausmark: ' . a:message
  echohl None
endfunction

function! s:Apply(channel, message) abort
  let fields = split(a:message, '|', 1)
  let [buffer, tick] = split(fields[0])
  let reply = {'bufnr': str2nr(buffer), 'changedtick': str2nr(tick), 'folds': fields[1]}
  call remove(s:inflight, reply.bufnr)
  let windows = win_findbuf(reply.bufnr)
  if empty(windows)
    return
  endif
  if getbufvar(reply.bufnr, 'changedtick') != reply.changedtick
    if getbufvar(reply.bufnr, 'mausmark_timer', -1) == -1
      call s:Schedule(reply.bufnr, 300)
    endif
    return
  endif

  if exists('*prop_add_list') && exists('*hlset')
    call s:Highlights(reply.bufnr, fields[2:])
    if !getbufvar(reply.bufnr, 'mausmark_listener', 0)
      call setbufvar(reply.bufnr, 'mausmark_listener', listener_add(function('s:EditHeadings'), reply.bufnr))
    endif
  endif
  let changed = getbufvar(reply.bufnr, 'mausmark_ranges', v:null) !=# reply.folds
        \ || type(getbufvar(reply.bufnr, 'mausmark_levels')) != v:t_list
  if changed
    let levels = repeat([0], getbufinfo(reply.bufnr)[0].linecount + 1)
    " The helper closes sections inside-out. Fill parents before children.
    for pair in reverse(split(reply.folds))
      let [first, last] = split(pair, ',')
      let depth = levels[first] + 1
      let levels[first : last] = repeat([depth], last - first + 1)
      let levels[first] = '>' . depth
    endfor
    call setbufvar(reply.bufnr, 'mausmark_levels', levels)
    call setbufvar(reply.bufnr, 'mausmark_ranges', reply.folds)
  endif
  call s:WindowFolds(windows, changed)
  call setbufvar(reply.bufnr, 'mausmark_tick', reply.changedtick)
endfunction

function! s:WindowFolds(windows, changed) abort
  for window in a:windows
    let info = getwininfo(window)[0]
    if gettabwinvar(info.tabnr, info.winnr, '&foldexpr') !=# 'get(b:mausmark_levels,v:lnum,0)'
      call win_execute(window, 'setlocal foldlevel=1 foldenable')
    elseif !a:changed && gettabwinvar(info.tabnr, info.winnr, '&foldmethod') ==# 'expr'
      continue
    endif
    " Reassigning foldexpr recomputes boundaries. zX also discards manual opens.
    call win_execute(window, 'setlocal foldmethod=expr foldexpr=get(b:mausmark_levels,v:lnum,0)')
  endfor
endfunction

function! s:EditHeadings(buffer, start, end, added, changes) abort
  " Vim moves properties with edits, including across a split. Repair only
  " parser-confirmed ATX properties, before Vim draws the affected lines.
  let first = a:added == 0 ? a:start : max([1, a:start - 1])
  let last = max([first, a:end + a:added - 1])
  let props = prop_list(first, {'bufnr': a:buffer, 'end_lnum': last, 'types': s:headings})
  for p in props
    if p.id != 1
      continue
    endif
    let text = getbufline(a:buffer, p.lnum)[0]
    let marker = p.start ? matchstr(strpart(text, p.col - 1), '^#\{1,6}\ze\%([ \t]\|$\)') : ''
    let length = strlen(text) - p.col + 1
    let group = 'MausmarkH' . strlen(marker)
    if p.end && group ==# p.type && length == p.length
      continue
    endif
    call prop_remove({'bufnr': a:buffer, 'type': p.type, 'id': 1, 'both': 1}, p.lnum, p.lnum)
    if !empty(marker)
      call prop_add(p.lnum, p.col, {'bufnr': a:buffer, 'type': group, 'id': 1, 'length': length})
    endif
  endfor
endfunction

function! s:Send(buffer) abort
  if !executable(s:helper)
    echoerr 'Mausmark: build the helper with ./build.sh vim-helper'
    return
  endif
  if !exists('s:job') || job_status(s:job) !=# 'run'
    let s:inflight = {}
    let s:job = job_start([s:helper], {'in_mode': 'raw', 'out_mode': 'nl',
          \ 'out_cb': function('s:Apply'), 'err_cb': function('s:Error')})
    if job_status(s:job) !=# 'run'
      echoerr 'Mausmark: could not start ' . s:helper
      return
    endif
  endif
  if has_key(s:inflight, a:buffer)
    return
  endif
  let text = join(getbufline(a:buffer, 1, '$'), "\n")
  if strlen(text) > 64 * 1024 * 1024
    echoerr 'Mausmark: snapshot exceeds 64 MiB'
    return
  endif
  let tick = getbufvar(a:buffer, 'changedtick')
  let header = printf("%d %d %d\n", a:buffer, tick, strlen(text))
  let s:inflight[a:buffer] = tick
  try
    call ch_sendraw(s:job, header . text)
  catch
    call remove(s:inflight, a:buffer)
    call s:Error(0, v:exception)
  endtry
endfunction

function! s:Idle(buffer, timer) abort
  if getbufvar(a:buffer, 'mausmark_timer', -1) != a:timer
    return
  endif
  call setbufvar(a:buffer, 'mausmark_timer', -1)
  let windows = win_findbuf(a:buffer)
  if empty(windows)
    return
  endif
  if getbufvar(a:buffer, 'mausmark_tick', -1) == getbufvar(a:buffer, 'changedtick')
        \ && type(getbufvar(a:buffer, 'mausmark_levels')) == v:t_list
    call s:WindowFolds(windows, 0)
  else
    call s:Send(a:buffer)
  endif
endfunction

function! s:Schedule(buffer, delay) abort
  call timer_stop(getbufvar(a:buffer, 'mausmark_timer', -1))
  let timer = timer_start(a:delay, function('s:Idle', [a:buffer]))
  call setbufvar(a:buffer, 'mausmark_timer', timer)
endfunction

function! s:Refresh() abort
  let b:mausmark_active = 1
  " MacVim enables syntax on startup. Avoid building syntax folds that the
  " helper's foldexpr will immediately replace.
  if &l:foldmethod ==# 'syntax'
    setlocal foldmethod=manual
  endif
  " FileType can fire before the loaded buffer has its final changedtick.
  call s:Schedule(bufnr(), 0)
endfunction

augroup mausmark_refresh
  autocmd!
  autocmd BufWinEnter * if get(b:, 'mausmark_active', 0) | call s:Schedule(bufnr(), 0) | endif
  autocmd TextChanged,TextChangedI,TextChangedP * if get(b:, 'mausmark_active', 0) | call s:Schedule(bufnr(), 300) | endif
augroup END

command! MausmarkRefresh call <SID>Refresh()
