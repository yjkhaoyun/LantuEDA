/*
 * LantuEDA Cloud Project Sync & Workspace Manager
 * - Manages hidden local workspace (%LOCALAPPDATA%\LantuEDA\workspace\u_<userId>\<projectUuid>)
 * - Lists, creates, renames, deletes cloud projects via Spring Boot API
 * - Packs/unpacks project ZIP archives (excluding backups/locks/.history) with deterministic MD5
 * - Uploads/downloads directly to/from Aliyun OSS using short-lived Private ACL presigned URLs
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <wx/filename.h>
#include <wx/string.h>

struct LANTU_CLOUD_PROJECT
{
    int64_t  id           = 0;
    wxString projectUuid;
    wxString projectName;
    wxString description;
    int      layers       = 2;
    wxString boardSize;
    int      version      = 0;
    int64_t  fileSize     = 0;
    wxString fileMd5;
    bool     hasCloudFile = false;
    wxString lastSyncTime;
    wxString createTime;
    wxString updateTime;
};

struct LANTU_CLOUD_LOCAL_META
{
    int64_t  userId        = 0;
    wxString projectUuid;
    wxString projectName;
    int      syncedVersion = 0;
    wxString syncedMd5;

    bool IsValid() const { return !projectUuid.IsEmpty(); }
};

class LANTU_CLOUD_MANAGER
{
public:
    static LANTU_CLOUD_MANAGER& Instance();

    /// Returns %LOCALAPPDATA%\LantuEDA\workspace\u_<userId> (auto-created)
    wxString GetUserWorkspaceDir() const;

    /// Returns %LOCALAPPDATA%\LantuEDA\workspace\u_<userId>\<projectUuid> (auto-created)
    wxString GetProjectDir( const wxString& aProjectUuid ) const;

    /// Read/write .lantu_cloud.json inside a project directory
    bool ReadProjectMeta( const wxString& aProjectDir, LANTU_CLOUD_LOCAL_META& aOutMeta ) const;
    bool WriteProjectMeta( const wxString& aProjectDir, const LANTU_CLOUD_LOCAL_META& aMeta ) const;

    /// Finds the .kicad_pro file inside a project directory (or builds default path if missing)
    wxFileName FindOrBuildProjectFile( const wxString& aProjectDir, const wxString& aProjectName ) const;

    /// Blocking API calls (invoke on worker thread when called from UI)
    bool FetchProjectList( std::vector<LANTU_CLOUD_PROJECT>& aOutList, wxString& aOutError );

    bool CreateCloudProject( const wxString& aProjectName,
                             const wxString& aDescription,
                             int aLayers,
                             LANTU_CLOUD_PROJECT& aOutProject,
                             wxString& aOutError );

    bool RenameCloudProject( const wxString& aProjectUuid,
                             const wxString& aNewName,
                             LANTU_CLOUD_PROJECT& aOutProject,
                             wxString& aOutError );

    bool DeleteCloudProject( const wxString& aProjectUuid, wxString& aOutError );

    /// Downloads latest cloud ZIP if remote version is newer (or missing locally),
    /// extracts to hidden workspace, and outputs the ready-to-load .kicad_pro path.
    bool DownloadAndPrepareProject( const LANTU_CLOUD_PROJECT& aProject,
                                    wxFileName& aOutProFile,
                                    bool& aOutNeedsInitStubs,
                                    wxString& aOutError );

    /// Packs project dir (filtering temp/lock/backup files), computes deterministic content MD5,
    /// checks /upload-url (skips if MD5 unchanged), PUTs directly to OSS Private ACL, and commits.
    bool SyncProjectDirToCloud( const wxString& aProjectDir,
                                const wxString& aProjectUuid,
                                const wxString& aProjectName,
                                bool& aOutSkipped,
                                int& aOutNewVersion,
                                wxString& aOutError );

    /// Exports a project directory to a user-chosen ZIP file (filtering temp/lock/.history files)
    bool ExportProjectToZip( const wxString& aProjectDir,
                             const wxString& aDestZipPath,
                             wxString& aOutError );

    /// Auto-sync interval in milliseconds (default 30 minutes; override via LANTU_AUTOSYNC_MINUTES)
    static int GetAutoSyncIntervalMs();

    /// Formats a byte count nicely (e.g. "245 KB", "1.4 MB")
    static wxString FormatFileSize( int64_t aBytes );

    /// Validates project name against Windows/cloud filename rules
    static bool ValidateProjectName( const wxString& aName, wxString& aOutError );

private:
    LANTU_CLOUD_MANAGER() = default;
    ~LANTU_CLOUD_MANAGER() = default;

    LANTU_CLOUD_MANAGER( const LANTU_CLOUD_MANAGER& ) = delete;
    LANTU_CLOUD_MANAGER& operator=( const LANTU_CLOUD_MANAGER& ) = delete;

    struct PackFileEntry
    {
        wxString fullPath;
        wxString relUnixPath; // e.g. "foo.kicad_pcb" or "sub/bar.kicad_sch"
    };

    static bool shouldSkipPath( const wxString& aRelUnixPath, const wxString& aFileName, bool aIsDir );
    static void collectProjectFiles( const wxString& aRootDir,
                                     const wxString& aCurrDir,
                                     const wxString& aRelPrefix,
                                     std::vector<PackFileEntry>& aOutFiles );
    static std::string computeDeterministicMd5( const std::vector<PackFileEntry>& aFiles );
    static bool        createZipArchive( const std::vector<PackFileEntry>& aFiles,
                                         const wxString& aZipPath,
                                         wxString& aOutError );
    static bool        extractZipArchive( const wxString& aZipPath,
                                          const wxString& aDestDir,
                                          wxString& aOutError );
    static void        cleanLocalProjectFilesForExtract( const wxString& aProjectDir );
};
