/*
 * kitty_portfwd.c - the port-forward display: the list of this session's
 * forwardings with their listening state, put on the clipboard and shown
 * on screen.
 */
#include <dirent.h>
#include <io.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/locking.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

// PuTTY includes
#include "putty.h"
#include "terminal.h"
#include "putty-rc.h"

// Windows-specific includes (windows.h must come first)
#include <windows.h>
#include "kitty_oldwin.h"   /* record what an older Windows does not have */
#include <psapi.h>
#include <iphlpapi.h>

// KiTTY includes
#include "kitty.h"
#include "kitty_defs.h"     /* KITTY_DEFAULT_SESSION */
#include "kitty_common.h"
#include "kitty_image.h"
#include "kitty_crypt.h"
#include "kitty_registry.h"
#include "kitty_tools.h"
#include "kitty_win.h"
#include "kitty_updater.h"
#include "kitty_winutil.h"
#include "kitty_dlgbox.h"
#include "kitty_launcher.h"
#include "winfont_fallback.h"
#include "kitty_msgbox.h"   /* themed MessageBox routing */
#include "kitty_oldwin_reg.h"   /* XP: RegDeleteTree/RegGetValue via oldwin */
#include "kitty_text.h"   /* shared captions and wordings (also for the .c files included below) */
#include "kitty_inikeys.h"   /* KI_*: the kitty.ini key names */
#include "kitty_notes.h"   /* the application notification, marked owed at startup */
#include "kitty_pwmem.h"   /* passwords wrapped in memory (kitty_commands.c too) */
#include "kitty_storage.h"
#include "kitty_gui.h"
#include "kitty_bridge.h"
#include "kitty_exportbundle.h"
#include "mini/mini.h"
#include "kitty_b64.h"
#include "kitty_store.h"
#include "kitty_portfwd.h"

	
// Port-forward display window
// Put the port-forward list on the clipboard and show it on screen
// [C] listening in the current process, [X] listening in another process,
// [-] not listening
DWORD (WINAPI *pGetExtendedTcpTable)(
  PVOID pTcpTable,
  PDWORD pdwSize,
  BOOL bOrder,
  ULONG ulAf,
  TCP_TABLE_CLASS TableClass,
  ULONG Reserved
) ;

int GetPortFwdState( const int port, const DWORD pid ) {
	int result = -1 ;
	MIB_TCPTABLE_OWNER_PID *pTCPInfo ;
	MIB_TCPROW_OWNER_PID *owner ;
	DWORD size ;
	DWORD dwResult ;
	DWORD dwLoop ;
	
	HMODULE hLib = LoadLibrary( "iphlpapi.dll" );

	if( hLib ) {
		pGetExtendedTcpTable = (DWORD (WINAPI *)(PVOID,PDWORD,BOOL,ULONG,TCP_TABLE_CLASS,ULONG)) 
		kitty_api_from(hLib, "iphlpapi.dll", "GetExtendedTcpTable", KITTY_API_OPTIONAL,
                                  KT_WINFEAT_TCP_PORT_OWNER) ;
		size = 0;
		if (!pGetExtendedTcpTable ||
		    pGetExtendedTcpTable(NULL, &size, 0, AF_INET,
		                         TCP_TABLE_OWNER_PID_LISTENER, 0) != ERROR_INSUFFICIENT_BUFFER) {
			FreeLibrary(hLib);
			return -1;
		}
		pTCPInfo = (MIB_TCPTABLE_OWNER_PID*)malloc(size) ;
		if (!pTCPInfo) {
			FreeLibrary(hLib);
			return -1;
		}
		dwResult = pGetExtendedTcpTable(pTCPInfo, &size, 0, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) ;
		if( pGetExtendedTcpTable && (dwResult == NO_ERROR) ) {
			if( pTCPInfo->dwNumEntries > 0 ) {
				for (dwLoop = 0; dwLoop < pTCPInfo->dwNumEntries; dwLoop++) {
					owner = &pTCPInfo->table[dwLoop];
					if ( owner->dwState == MIB_TCP_STATE_LISTEN ) {
						if( ntohs(owner->dwLocalPort) == port ) {
							if( pid == owner->dwOwningPid ) { 
								result = 0 ; 
							} else { 
								result = owner->dwOwningPid ; 
							}
							break;
						}
					}
				}
			}
		}
		
		free(pTCPInfo) ;
		FreeLibrary( hLib ) ;
	}
	return result ;
}

int ShowPortfwd( HWND hwnd, Conf * conf ) {
	/* the whole list, however long (it was a fixed 2100-byte array cut at
	 * 2000 characters, and the legend added after the cut ran past it) */
	strbuf *pf = strbuf_new() ;
	char *key, *val;
	int ret ;
	for (val = conf_get_str_strs(conf, CONF_portfwd, NULL, &key) ;
		val != NULL;
		val = conf_get_str_strs(conf, CONF_portfwd, key, &key)) {
		char *p;
		if (( key[0]=='R' ) || ( key[1]=='R' )) {
			p = dupprintf("[-] %s \t\t<-- \t%s\n", (key[1]=='R')? key+2 : key+1,val) ;
		} else if (( key[0]=='L' ) || ( key[1]=='L' )) {
			char *key_pos = (key[1]=='L')? key+2 : key+1 ;
			int res ;
			switch( res=GetPortFwdState( atoi(key_pos), GetCurrentProcessId() ) ) {
				case -1:
					p = dupprintf("[-] %s \t\t--> \t%s\n", key_pos,val) ;
					break ;
				case 0:
					p = dupprintf("[C] %s \t\t--> \t%s\n", key_pos,val) ;
					break ;
				default:
					p = dupprintf("[X] %s(%u)\t--> \t%s\n", key_pos,(unsigned int)res,val) ;
			}
		} else if (( key[0]=='D' ) || ( key[1]=='D' )) {
			p = dupprintf("D%s\t\n", key+1) ;
		} else {
			p = dupprintf("%s\t%s\n", key, val) ;
		}
		put_dataz( pf, p ) ;
		sfree(p) ;
	}
	/*
	MIB_TCPTABLE_OWNER_PID *pTCPInfo;
	MIB_TCPROW_OWNER_PID *owner;
	DWORD size;
	DWORD dwResult;
	DWORD dwLoop;

	HMODULE hLib = LoadLibrary( "iphlpapi.dll" );

	if( hLib ) {
		pGetExtendedTcpTable = (DWORD (WINAPI *)(PVOID,PDWORD,BOOL,ULONG,TCP_TABLE_CLASS,ULONG))
		kitty_api_from(hLib, "iphlpapi.dll", "GetExtendedTcpTable", KITTY_API_OPTIONAL,
                                  "naming the program that owns a TCP port");
	}
	dwResult = pGetExtendedTcpTable(NULL, &size, 0, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
	pTCPInfo = (MIB_TCPTABLE_OWNER_PID*)malloc(size);
	dwResult = pGetExtendedTcpTable(pTCPInfo, &size, 0, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);

	for (val = conf_get_str_strs(conf, CONF_portfwd, NULL, &key);
		val != NULL;
		val = conf_get_str_strs(conf, CONF_portfwd, key, &key)) {
		char *p;
		
		if (( key[0]=='R' ) || ( key[1]=='R' )) {
			p = dupprintf("[-] %s \t\t<-- \t%s\n", (key[1]=='R')? key+2 : key+1,val);
		} else if (( key[0]=='L' ) || ( key[1]=='L' )) {
			char *key_pos = (key[1]=='L')? key+2 : key+1;
			if( pGetExtendedTcpTable && (dwResult == NO_ERROR) ) {
				int found=0 ;
				if( pTCPInfo->dwNumEntries > 0 ) {
					for (dwLoop = 0; dwLoop < pTCPInfo->dwNumEntries; dwLoop++) {
						owner = &pTCPInfo->table[dwLoop];
						if ( owner->dwState == MIB_TCP_STATE_LISTEN ) {
							if( ntohs(owner->dwLocalPort) == atoi(key_pos) ) {
								if( GetCurrentProcessId() == owner->dwOwningPid ) p = dupprintf("[C] %s \t\t--> \t%s\n", key_pos,val);
								else p = dupprintf("[X] %s(%u)\t--> \t%s\n", key_pos,(unsigned int)owner->dwOwningPid,val) ;
								found=1;
								break;
							}
						}
					}
				}
				if( !found ) { p = dupprintf("[-] %s \t\t--> \t%s\n", key_pos,val); }
			} else {
				p = dupprintf("[-] %s \t\t--> \t%s\n", key_pos,val);
			}
		} else if (( key[0]=='D' ) || ( key[1]=='D' )) {
			p = dupprintf("D%s\t\n", key+1) ;
		} else {
			p = dupprintf("%s\t%s\n", key, val) ;
		}
		
		strcat( pf, p ) ;
		sfree(p);
	}
	
	if( hLib ) { FreeLibrary( hLib ) ; }
	*/
	/* KiTTY: a modeless box, the legend as its text and the list in its
	 * read-only field (an edit control: CRLF line ends). It is opened from a
	 * live session's menu, and a modal box stopped that session until it was
	 * closed. */
	{
		const char *legend = KT_MAIN_PORTFWD_LEGEND ;
		char *list = snewn( 2 * pf->len + 1, char ) ;
		char *d = list, *s ;
		for( s = pf->s ; *s ; s++ ) {
			if( *s == '\n' ) *d++ = '\r' ;
			*d++ = *s ;
		}
		*d = '\0' ;
		while( *legend == '\n' ) legend++ ;
		kitty_info_modeless( hwnd, KT_CAP_PORT_FORWARDING, legend, list[0] ? list : NULL, NULL ) ;
		sfree( list ) ;
	}
	put_dataz( pf, KT_MAIN_PORTFWD_LEGEND ) ;
	ret = SetTextToClipboard( pf->s ) ;
	strbuf_free( pf ) ;
	return ret ;
}

/* Compact live manager. The two maps contain configured and paused rules;
 * the existing backend remains the sole owner of listening sockets. */
#include "platform.h"
#include "kitty_theme.h"
#include <commctrl.h>

typedef struct {
    Conf *live, *paused;
    bool (*apply)(void *, Conf *);
    void *ctx;
    char *editing;
    bool editing_paused;
} FwdManager;

static const char *fwd_source(const char *key)
{
    if (*key == '4' || *key == '6' || *key == 'A')
        key++;
    return *key ? key + 1 : key;
}

static int fwd_type(const char *key, const char *val)
{
    if (!strcmp(val, "D"))
        return 2;
    return fwd_source(key) > key && fwd_source(key)[-1] == 'R' ? 1 : 0;
}

static int fwd_port(const char *s)
{
    const char *colon = host_strrchr(s, ':');
    if (colon)
        s = colon + 1;
    if (!*s || strlen(s) > 5 || strspn(s, "0123456789") != strlen(s))
        return 0;
    int port = atoi(s);
    return port > 0 && port <= 65535 ? port : 0;
}

static char *fwd_input(HWND h, int id)
{
    HWND ctl = GetDlgItem(h, id);
    int len = GetWindowTextLengthA(ctl);
    char *s = snewn(len + 1, char);
    GetWindowTextA(ctl, s, len + 1);
    return s;
}

static void fwd_message(HWND h, const char *text)
{
    SetDlgItemTextA(h, IDC_PF_MESSAGE, text);
}

static const char *fwd_status(const char *key, const char *val, bool paused)
{
    if (paused)
        return "Paused";
    if (fwd_type(key, val) == 1)
        return "Remote (unverified)";
    int port = fwd_port(fwd_source(key));
    if (!port || *key == '6')
        return "Unverified";
    int state = GetPortFwdState(port, GetCurrentProcessId());
    return state == 0 ? "Listening (IPv4)" :
        state > 0 ? "Port in use" : "Not detected";
}

static void fwd_cell(HWND list, int row, int col, const char *text)
{
    LVITEMA item = {0};
    item.iSubItem = col;
    item.pszText = (char *)text;
    SendMessageA(list, LVM_SETITEMTEXTA, row, (LPARAM)&item);
}

static int fwd_count(Conf *conf)
{
    int n = 0;
    while (conf_get_str_nthstrkey(conf, CONF_portfwd, n))
        n++;
    return n;
}

static const char *fwd_selected(HWND h, FwdManager *m, bool *paused)
{
    int row = ListView_GetNextItem(GetDlgItem(h, IDC_PF_LIST), -1, LVNI_SELECTED);
    int n = fwd_count(m->live);
    if (row < 0)
        return NULL;
    *paused = row >= n;
    return conf_get_str_nthstrkey(*paused ? m->paused : m->live,
                                  CONF_portfwd, *paused ? row-n : row);
}

static void fwd_buttons(HWND h, FwdManager *m)
{
    bool paused = false;
    bool selected = fwd_selected(h, m, &paused) != NULL;
    EnableWindow(GetDlgItem(h, IDC_PF_EDIT), selected);
    EnableWindow(GetDlgItem(h, IDC_PF_PAUSE), selected);
    EnableWindow(GetDlgItem(h, IDC_PF_REMOVE), selected);
    SetDlgItemTextA(h, IDC_PF_PAUSE, paused ? KT_PF_RESUME : KT_PF_PAUSE);
}

static void fwd_list(HWND h, FwdManager *m, bool rebuild)
{
    HWND list = GetDlgItem(h, IDC_PF_LIST);
    int row = 0;
    if (rebuild)
        ListView_DeleteAllItems(list);
    for (int p = 0; p < 2; p++) {
        Conf *map = p ? m->paused : m->live;
        char *key;
        for (int i = 0; (key = conf_get_str_nthstrkey(map, CONF_portfwd, i)); i++, row++) {
            const char *val = conf_get_str_str(map, CONF_portfwd, key);
            const char *status = fwd_status(key, val, p != 0);
            if (!rebuild) {
                fwd_cell(list, row, 0, status);
                continue;
            }
            LVITEMA item = {0};
            item.mask = LVIF_TEXT;
            item.iItem = row;
            item.pszText = (char *)status;
            SendMessageA(list, LVM_INSERTITEMA, 0, (LPARAM)&item);
            int type = fwd_type(key, val);
            char *source = dupprintf("%s%s", *key == '4' ? "IPv4 " :
                                      *key == '6' ? "IPv6 " : "", fwd_source(key));
            fwd_cell(list, row, 1, type == 2 ? "SOCKS" : type == 1 ? "Remote" : "Local");
            fwd_cell(list, row, 2, source);
            fwd_cell(list, row, 3, type == 2 ? "-" : val);
            sfree(source);
        }
    }
    fwd_buttons(h, m);
}

static void fwd_reset(HWND h, FwdManager *m)
{
    sfree(m->editing);
    m->editing = NULL;
    SetDlgItemTextA(h, IDC_PF_SOURCE, "");
    SetDlgItemTextA(h, IDC_PF_DEST, "");
    SendDlgItemMessage(h, IDC_PF_TYPE, CB_SETCURSEL, 0, 0);
    EnableWindow(GetDlgItem(h, IDC_PF_DEST), TRUE);
    SetDlgItemTextA(h, IDC_PF_ADD, KT_PF_ADD);
    fwd_message(h, "Local: blank destination uses localhost and the source port.");
}

static void fwd_edit(HWND h, FwdManager *m)
{
    bool paused;
    const char *key = fwd_selected(h, m, &paused);
    if (!key)
        return;
    const char *val = conf_get_str_str(paused ? m->paused : m->live, CONF_portfwd, key);
    sfree(m->editing);
    m->editing = dupstr(key);
    m->editing_paused = paused;
    int type = fwd_type(key, val);
    SendDlgItemMessage(h, IDC_PF_TYPE, CB_SETCURSEL, type, 0);
    SetDlgItemTextA(h, IDC_PF_SOURCE, fwd_source(key));
    SetDlgItemTextA(h, IDC_PF_DEST, type == 2 ? "" : val);
    EnableWindow(GetDlgItem(h, IDC_PF_DEST), type != 2);
    SetDlgItemTextA(h, IDC_PF_ADD, KT_PF_SAVE);
    fwd_message(h, "Editing selected rule. Save replaces it, Clear cancels.");
    SetFocus(GetDlgItem(h, IDC_PF_SOURCE));
}

static bool fwd_commit(HWND h, FwdManager *m, Conf *candidate)
{
    bool ok = m->apply(m->ctx, candidate);
    conf_free(candidate);
    if (!ok)
        fwd_message(h, "Session disconnected. No live change was made.");
    return ok;
}

static bool fwd_exists(Conf *map, const char *key)
{
    return conf_get_str_str_opt(map, CONF_portfwd, key) != NULL;
}

static void fwd_save(HWND h, FwdManager *m)
{
    char *source = fwd_input(h, IDC_PF_SOURCE);
    char *dest = fwd_input(h, IDC_PF_DEST);
    char *key = NULL;
    int type = (int)SendDlgItemMessage(h, IDC_PF_TYPE, CB_GETCURSEL, 0, 0);
    int port = fwd_port(source);
    if (!port || strpbrk(source, " \t\r\n") || type < 0 || type > 2) {
        fwd_message(h, "Enter a valid source port (1-65535).");
        goto done;
    }
    if (type == 2) {
        sfree(dest);
        dest = dupstr("D");
    } else if (type == 0 && !*dest) {
        sfree(dest);
        dest = dupprintf("localhost:%d", port);
    }
    if (type != 2 && (!host_strrchr(dest, ':') ||
        host_strrchr(dest, ':') == dest || !fwd_port(dest) ||
        strpbrk(dest, " \t\r\n"))) {
        fwd_message(h, "Enter a destination host:port (port 1-65535).");
        goto done;
    }
    char family[2] = {0};
    if (m->editing && strchr("46A", *m->editing))
        family[0] = *m->editing;
    key = dupprintf("%s%c%s", family, type == 1 ? 'R' : 'L', source);
    bool same = m->editing && !strcmp(key, m->editing);
    bool paused = m->editing && m->editing_paused;
    if ((fwd_exists(m->live, key) && !(same && !paused)) ||
        (fwd_exists(m->paused, key) && !(same && paused))) {
        fwd_message(h, "That forwarding already exists.");
        goto done;
    }
    Conf *map = paused ? m->paused : conf_copy(m->live);
    if (m->editing)
        conf_del_str_str(map, CONF_portfwd, m->editing);
    conf_set_str_str(map, CONF_portfwd, key, dest);
    if (paused || fwd_commit(h, m, map)) {
        fwd_reset(h, m);
        fwd_list(h, m, true);
        fwd_message(h, paused ? "Paused rule updated." : "Forwarding requested.");
        SetFocus(GetDlgItem(h, IDC_PF_SOURCE));
    }
done:
    sfree(key);
    sfree(source);
    sfree(dest);
}

static void fwd_action(HWND h, FwdManager *m, bool toggle)
{
    bool paused;
    const char *selected = fwd_selected(h, m, &paused);
    if (!selected)
        return;
    char *key = dupstr(selected);
    Conf *candidate = conf_copy(m->live);
    const char *val = conf_get_str_str(paused ? m->paused : m->live, CONF_portfwd, key);
    bool ok = true;
    if (paused && toggle && fwd_exists(m->live, key)) {
        fwd_message(h, "An active rule already uses that source.");
        conf_free(candidate);
        sfree(key);
        return;
    }
    if (paused) {
        if (toggle) {
            conf_set_str_str(candidate, CONF_portfwd, key, val);
            ok = fwd_commit(h, m, candidate);
        } else {
            conf_free(candidate);
        }
        if (ok)
            conf_del_str_str(m->paused, CONF_portfwd, key);
    } else {
        char *saved = toggle ? dupstr(val) : NULL;
        conf_del_str_str(candidate, CONF_portfwd, key);
        ok = fwd_commit(h, m, candidate);
        if (ok && toggle)
            conf_set_str_str(m->paused, CONF_portfwd, key, saved);
        sfree(saved);
    }
    if (ok) {
        fwd_reset(h, m);
        fwd_list(h, m, true);
        fwd_message(h, toggle ? (paused ? "Resume requested." : "Forwarding paused.") :
                    "Forwarding removed.");
    }
    sfree(key);
}

static void fwd_init(HWND h, FwdManager *m)
{
    HWND list = GetDlgItem(h, IDC_PF_LIST);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    RECT r;
    GetClientRect(list, &r);
    const char *names[] = {"Status", "Type", "Source", "Destination"};
    int widths[] = {29, 13, 23, 35};
    for (int i = 0; i < 4; i++) {
        LVCOLUMNA col = {0};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = (char *)names[i];
        col.cx = (r.right - GetSystemMetrics(SM_CXVSCROLL)) * widths[i] / 100;
        SendMessageA(list, LVM_INSERTCOLUMNA, i, (LPARAM)&col);
    }
    SendDlgItemMessageA(h, IDC_PF_TYPE, CB_ADDSTRING, 0, (LPARAM)"Local");
    SendDlgItemMessageA(h, IDC_PF_TYPE, CB_ADDSTRING, 0, (LPARAM)"Remote");
    SendDlgItemMessageA(h, IDC_PF_TYPE, CB_ADDSTRING, 0, (LPARAM)"Dynamic");
    fwd_reset(h, m);
    fwd_list(h, m, true);
    kitty_theme_apply_hooked(h);
    kitty_dialog_icon(h, GetWindow(h, GW_OWNER));
    kitty_centre_on_owner(h);
    SetTimer(h, 1, 2000, NULL);
    ShowWindow(h, SW_SHOW);
    SetFocus(GetDlgItem(h, IDC_PF_SOURCE));
}

static INT_PTR fwd_dialog(HWND h, UINT msg, WPARAM wp, LPARAM lp, void *ctx)
{
    FwdManager *m = ctx;
    switch (msg) {
      case WM_INITDIALOG:
        fwd_init(h, m);
        return FALSE;
      case WM_TIMER:
        fwd_list(h, m, false);
        return TRUE;
      case WM_NOTIFY: {
        NMHDR *n = (NMHDR *)lp;
        if (n->idFrom != IDC_PF_LIST)
            break;
        if (n->code == LVN_ITEMCHANGED)
            fwd_buttons(h, m);
        if (n->code == NM_DBLCLK)
            fwd_edit(h, m);
        if (n->code == LVN_KEYDOWN && ((NMLVKEYDOWN *)lp)->wVKey == VK_DELETE)
            fwd_action(h, m, false);
        return TRUE;
      }
      case WM_COMMAND:
        switch (LOWORD(wp)) {
          case IDC_PF_ADD: fwd_save(h, m); return TRUE;
          case IDC_PF_EDIT: fwd_edit(h, m); return TRUE;
          case IDC_PF_PAUSE: fwd_action(h, m, true); return TRUE;
          case IDC_PF_REMOVE: fwd_action(h, m, false); return TRUE;
          case IDC_PF_RESET: fwd_reset(h, m); return TRUE;
          case IDC_PF_REFRESH: fwd_list(h, m, false); return TRUE;
          case IDC_PF_TYPE:
            if (HIWORD(wp) == CBN_SELCHANGE)
                EnableWindow(GetDlgItem(h, IDC_PF_DEST),
                             SendDlgItemMessage(h, IDC_PF_TYPE, CB_GETCURSEL, 0, 0) != 2);
            return TRUE;
          case IDCANCEL: ShinyEndDialog(h, 0); return TRUE;
        }
        break;
      case WM_CLOSE: ShinyEndDialog(h, 0); return TRUE;
      case WM_DESTROY: KillTimer(h, 1); return TRUE;
      case WM_CTLCOLORDLG: case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
      case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: {
        HBRUSH b = kitty_theme_ctlcolor(h, msg, wp, lp);
        if (b)
            return (INT_PTR)b;
        break;
      }
    }
    return FALSE;
}

void kitty_reconf_wait(void);
void ShowPortfwdManager(HWND owner, Conf *conf, Conf *paused,
                       bool (*apply)(void *, Conf *), void *ctx)
{
    FwdManager m = {conf, paused, apply, ctx, NULL, false};
    ShinyDialogBoxPumped(hinst, MAKEINTRESOURCE(IDD_PF_MANAGER),
                         "PuTTYConfigBox", owner, fwd_dialog, &m,
                         kitty_reconf_wait);
    sfree(m.editing);
}
