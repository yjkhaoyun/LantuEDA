/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 1992-2012 Jean-Pierre Charras, jp.charras at wanadoo.fr
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file project_tree_pane.h
 */


#ifndef TREEPRJ_FRAME_H
#define TREEPRJ_FRAME_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <wx/datetime.h>
#include <wx/fswatcher.h>
#include <wx/laywin.h>
#include <wx/timer.h>
#include <wx/treebase.h>

#include <git/kicad_git_common.h>
#include "lantu_cloud_manager.h"
#include "tree_file_type.h"


class KICAD_MANAGER_FRAME;
class PROJECT_TREE_ITEM;
class PROJECT_TREE;
class wxBoxSizer;
class wxButton;
class wxListCtrl;
class wxListEvent;
class wxPanel;
class wxStaticText;

/** PROJECT_TREE_PANE
 * Window to display LantuEDA cloud projects and current project file tree
 */
class PROJECT_TREE_PANE : public wxSashLayoutWindow
{
    friend class PROJECT_TREE_ITEM;

public:
    PROJECT_TREE_PANE( KICAD_MANAGER_FRAME* parent );
    ~PROJECT_TREE_PANE();

    /**
     * Create or modify the tree showing project file names
     */
    void ReCreateTreePrj();

    /**
     * Reinit the watched paths
     * Should be called after opening a new project to
     * rebuild the list of watched paths.
     * Should be called *after* the main loop event handler is started
     */
    void FileWatcherReset();

    /**
     * Delete all @ref m_TreeProject entries
     */
    void EmptyTreePrj();

    // --- LantuEDA Cloud Project Workflow ---
    void RefreshCloudProjectsAsync();
    bool CreateNewCloudProjectInteractive();
    void OpenCloudProjectByIndex( long aIndex );
    void SyncCurrentProjectToCloudAsync( bool aSilent, bool aFlushEditors = true, bool aFromSave = false );
    void SyncCurrentProjectToCloudBlocking();
    void ScheduleSaveTriggeredCloudSync( int aDelayMs = 2000 );
    void HighlightActiveCloudProject();

protected:
    static wxString GetFileExt( TREE_FILE_TYPE type );

    std::vector<PROJECT_TREE_ITEM*> GetSelectedData();

    PROJECT_TREE_ITEM* GetItemIdData( wxTreeItemId aId );

private:
    void onSelect( wxTreeEvent& Event );
    void onExpand( wxTreeEvent& Event );
    void onRight( wxTreeEvent& Event );
    void onOpenSelectedFileWithTextEditor( wxCommandEvent& event );
    void onDeleteFile( wxCommandEvent& event );
    void onRenameFile( wxCommandEvent& event );
    void onOpenDirectory( wxCommandEvent& event );
    void onCreateNewDirectory( wxCommandEvent& event );
    void onSwitchToSelectedProject( wxCommandEvent& event );
    void onIdle( wxIdleEvent& aEvent );
    void onPaint( wxPaintEvent& aEvent );
    void onPaneSize( wxSizeEvent& aEvent );

    // --- LantuEDA Cloud UI & Sync Handlers ---
    void initCloudPanel();
    void populateCloudListUi();
    void updateCloudListColumns();
    void setCloudStatusText( const wxString& aText );
    void flushOpenEditorsToDisk();
    void onCloudListActivated( wxListEvent& aEvent );
    void onCloudListRightClick( wxListEvent& aEvent );
    void onCloudAutoSyncTimer( wxTimerEvent& aEvent );
    void onCloudSaveDebounceTimer( wxTimerEvent& aEvent );
    bool isCloudSyncRelevantFile( const wxFileName& aFile ) const;
    void onCloudRenameProject( const LANTU_CLOUD_PROJECT& aProject );
    void onCloudDeleteProject( const LANTU_CLOUD_PROJECT& aProject );
    void onCloudExportZip( const LANTU_CLOUD_PROJECT& aProject );

    void onGitInitializeProject( wxCommandEvent& event );
    void onGitRemoteSettings( wxCommandEvent& event );
    void onGitCommit( wxCommandEvent& event );
    void onGitAmendCommit( wxCommandEvent& event );
    void onGitPullProject( wxCommandEvent& event );
    void onGitPushProject( wxCommandEvent& event );
    void onGitSwitchBranch( wxCommandEvent& event );
    void onGitCompare( wxCommandEvent& event );
    void onGitRemoveVCS( wxCommandEvent& event );
    void onGitAddToIndex( wxCommandEvent& event );
    void onGitRemoveFromIndex( wxCommandEvent& event );
    void onGitSyncProject( wxCommandEvent& event );
    void onGitFetch( wxCommandEvent& event );
    void onGitResolveConflict( wxCommandEvent& event );
    void onGitRevertLocal( wxCommandEvent& event );
    void onRunSelectedJobsFile( wxCommandEvent& event );
    void updateGitStatusIcons();
    void updateGitStatusIconMap();
    void updateTreeCache();
    void releaseGitRepo();
    bool hasChangedFiles();
    bool hasLocalCommits();
    void shutdownFileWatcher();

    wxTreeItemId addItemToProjectTree( const wxString& aName, const wxTreeItemId& aParent,
                                       std::vector<wxString>* aProjectNames, bool aRecurse );

    wxTreeItemId findSubdirTreeItem( const wxString& aSubDir );
    void onFileSystemEvent( wxFileSystemWatcherEvent& event );
    void onThemeChanged( wxSysColourChangedEvent& aEvent );
    bool canFileBeAddedToVCS( const wxString& aFilePath );
    void onGitSyncTimer( wxTimerEvent& event );
    void onGitStatusTimer( wxTimerEvent& event );
    void gitStatusTimerHandler();
    void showGitFeedback( const wxString& aText );
    void onGitFeedbackTimer( wxTimerEvent& event );

public:
    KICAD_MANAGER_FRAME*    m_Parent;
    PROJECT_TREE*           m_TreeProject;

private:
    bool                    m_isRenaming;
    wxTreeItemId            m_root;
    std::vector<wxString>   m_filters;
    wxFileSystemWatcher*    m_watcher;
    PROJECT_TREE_ITEM*      m_selectedItem;
    bool                    m_watcherNeedReset;
    int                     m_gitLastError;
    wxString                m_gitCurrentBranchName;
    wxString                m_gitCurrentUpstream;
    wxTimer                 m_gitSyncTimer;
    wxTimer                 m_gitStatusTimer;
    wxTimer                 m_gitFeedbackTimer;
    std::future<void>       m_gitSyncTask;
    std::future<void>       m_gitStatusIconTask;

    std::mutex                                       m_gitTreeCacheMutex;
    std::unordered_map<wxString, wxTreeItemId>       m_gitTreeCache;
    std::mutex                                       m_gitStatusMutex;
    std::map<wxTreeItemId, KIGIT_COMMON::GIT_STATUS> m_gitStatusIcons;
    bool                                             m_gitIconsInitialized;

    // LantuEDA Cloud Panel & 30-min Auto-Sync
    std::shared_ptr<std::atomic<bool>> m_cloudAlive;
    std::atomic<bool>                  m_cloudSyncInFlight{ false };
    std::atomic<bool>                  m_cloudSyncPending{ false };
    std::atomic<bool>                  m_cloudFetchInFlight{ false };
    std::chrono::steady_clock::time_point m_cloudSuppressWatcherUntil{};
    int64_t                            m_cloudLoadedUserId = 0;
    wxBoxSizer*                        m_mainSizer         = nullptr;
    wxPanel*                           m_cloudPanel        = nullptr;
    wxListCtrl*                        m_cloudList         = nullptr;
    wxStaticText*                      m_cloudStatusLabel  = nullptr;
    wxButton*                          m_btnCloudNew       = nullptr;
    wxButton*                          m_btnCloudRefresh   = nullptr;
    wxButton*                          m_btnCloudSync      = nullptr;
    std::vector<LANTU_CLOUD_PROJECT>   m_cloudProjects;
    wxTimer                            m_cloudAutoSyncTimer;
    wxTimer                            m_cloudSaveDebounceTimer;

    DECLARE_EVENT_TABLE()
};

#endif    // TREEPRJ_FRAME_H
