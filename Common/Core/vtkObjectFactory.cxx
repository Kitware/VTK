// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkObjectFactory.h"

#include "vtkCollectionRange.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkObjectFactoryCollection.h"
#include "vtkOverrideAttribute.h"
#include "vtkOverrideInformation.h"
#include "vtkOverrideInformationCollection.h"
#include "vtkVersion.h"

#include "vtksys/SystemTools.hxx"

#include <cctype>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{

/**
 * Data structure representing one element from the preference list.
 */
struct PreferenceToken
{
  PreferenceToken(const std::string& key, const std::vector<std::string>& values)
    : Key(key)
    , Values(values)
  {
  }

  std::string Key;
  std::vector<std::string> Values;
};

/**
 * Convert the raw preference string to  a vector of PreferenceToken.
 */
std::vector<PreferenceToken> ParsePreferences(const std::string& rawPreferences)
{
  std::vector<PreferenceToken> parsedPreferences;

  // preferences are like "keyA=valueA1,valueA2,...;keyB=valueB1,valueB2,...;..."
  for (const std::string& preference : vtksys::SystemTools::SplitString(rawPreferences, ';'))
  {
    // split into key and values
    const auto keyValues = vtksys::SystemTools::SplitString(preference, '=');
    if (keyValues.size() != 2)
    {
      vtkLog(WARNING,
        "Invalid format for vtkObjectFactory preference: '" << preference
                                                            << "'. Expected format "
                                                               "'key=value1,value2,...'");
      continue;
    }

    const std::string& key = keyValues[0];
    // get the individual value strings.
    std::vector<std::string> values = vtksys::SystemTools::SplitString(keyValues[1], ',');
    parsedPreferences.emplace_back(key, values);
  }

  return parsedPreferences;
}

/**
 * Compute a score value for the given attribute chain based on the preferences.
 */
int ComputeOverrideAttributeScore(
  vtkOverrideAttribute* overrideAttributes, const std::vector<PreferenceToken>& preferences)
{
  int score = 0;
  for (auto* attribute = overrideAttributes; attribute != nullptr; attribute = attribute->GetNext())
  {
    const char* attributeKey = attribute->GetName();
    const char* attributeValue = attribute->GetValue();
    if (attributeKey == nullptr || !*attributeKey || attributeValue == nullptr || !*attributeValue)
    {
      vtkLogF(WARNING, "Override attribute key or value has invalid format, skipping.");
      continue;
    }

    const auto keyIt = std::find_if(preferences.cbegin(), preferences.cend(),
      [attributeKey](const PreferenceToken& token) { return token.Key == attributeKey; });

    if (keyIt == preferences.end())
    {
      continue;
    }

    const auto valueIt = std::find(keyIt->Values.cbegin(), keyIt->Values.cend(), attributeValue);
    const int scoreDelta = valueIt != keyIt->Values.end() ? +1 : -1;
    score += scoreDelta;
  }

  return score;
}

/**
 * Iterate through all token values and return the first match against the override information.
 * Otherwise, return nullptr.
 */
vtkSmartPointer<vtkOverrideInformation> FindFirstOverrideInfoMatch(
  vtkSmartPointer<vtkOverrideInformationCollection> overrideInfos, const PreferenceToken& token)
{
  for (const std::string& value : token.Values)
  {
    for (vtkOverrideInformation* overrideInfo : vtk::Range(overrideInfos.Get()))
    {
      for (auto* attribute = overrideInfo->GetOverrideAttributes(); attribute != nullptr;
           attribute = attribute->GetNext())
      {
        const char* attributeKey = attribute->GetName();
        const char* attributeValue = attribute->GetValue();
        if (attributeKey == nullptr || !*attributeKey || attributeValue == nullptr ||
          !*attributeValue)
        {
          vtkLogF(WARNING, "Override attribute key or value has invalid format, skipping.");
          continue;
        }

        if (token.Key == attributeKey && value == attributeValue)
        {
          return overrideInfo;
        }
      }
    }
  }

  return nullptr;
}

}

vtkObjectFactoryCollection* vtkObjectFactory::RegisteredFactories = nullptr;
static unsigned int vtkObjectFactoryRegistryCleanupCounter = 0;

std::string& vtkObjectFactory::Preferences()
{
  static std::string instance;
  return instance;
};

vtkObjectFactoryRegistryCleanup::vtkObjectFactoryRegistryCleanup()
{
  ++vtkObjectFactoryRegistryCleanupCounter;
}

vtkObjectFactoryRegistryCleanup::~vtkObjectFactoryRegistryCleanup()
{
  if (--vtkObjectFactoryRegistryCleanupCounter == 0)
  {
    vtkObjectFactory::UnRegisterAllFactories();
  }
}

// Create an instance of a named vtk object using the loaded
// factories

vtkObject* vtkObjectFactory::CreateInstance(const char* className, bool)
{
  if (!vtkObjectFactory::RegisteredFactories)
  {
    vtkObjectFactory::Init();
  }

  if (!vtkObjectFactory::Preferences().empty())
  {
    vtkNew<vtkOverrideInformationCollection> overrideInfos;
    vtkObjectFactory::GetOverrideInformation(className, overrideInfos);

    std::vector<::PreferenceToken> preferences =
      ::ParsePreferences(vtkObjectFactory::Preferences());

    int bestScore = 0;
    vtkNew<vtkOverrideInformationCollection> bestOverrideInfos;
    // Append override infos with highest score into bestOverrideInfos.
    for (vtkOverrideInformation* overrideInfo : vtk::Range(overrideInfos.Get()))
    {
      int score =
        ::ComputeOverrideAttributeScore(overrideInfo->GetOverrideAttributes(), preferences);

      if (score > bestScore)
      {
        bestScore = score;
        bestOverrideInfos->RemoveAllItems();
        bestOverrideInfos->AddItem(overrideInfo);
      }
      else if (score == bestScore)
      {
        bestOverrideInfos->AddItem(overrideInfo);
      }
    }

    vtkSmartPointer<vtkOverrideInformation> bestOverrideInfo;
    // If multiple override informations have the same highest score, the priority is determined by
    // the preference value order.
    if (bestOverrideInfos->GetNumberOfItems() > 1)
    {
      for (const ::PreferenceToken& token : preferences)
      {
        bestOverrideInfo = ::FindFirstOverrideInfoMatch(bestOverrideInfos, token);
        if (bestOverrideInfo)
        {
          break;
        }
      }
    }
    else
    {
      bestOverrideInfo =
        vtkOverrideInformation::SafeDownCast(bestOverrideInfos->GetItemAsObject(0));
    }

    if (bestOverrideInfo)
    {
      vtkObject* newobject = bestOverrideInfo->GetObjectFactory()->CreateObject(className);
      if (newobject)
      {
        return newobject;
      }
    }
  } // end if preferences not empty

  // Do not use vtk::Range here to prevent vtkGarbageCollector trigger
  vtkCollectionSimpleIterator cookie;
  vtkObjectFactory::RegisteredFactories->InitTraversal(cookie);
  while (auto* factory = static_cast<vtkObjectFactory*>(
           vtkObjectFactory::RegisteredFactories->GetNextItemAsObject(cookie)))
  {
    vtkObject* newobject = factory->CreateObject(className);
    if (newobject)
    {
      return newobject;
    }
  }

  return nullptr;
}

// A one time initialization method.
void vtkObjectFactory::Init()
{
  // Don't do anything if we are already initialized
  if (vtkObjectFactory::RegisteredFactories)
  {
    return;
  }

  vtkObjectFactory::RegisteredFactories = vtkObjectFactoryCollection::New();
  vtkObjectFactory::RegisterDefaults();

  if (vtksys::SystemTools::GetEnv("VTK_AUTOLOAD_PATH"))
  {
    vtkErrorWithObjectMacro(nullptr,
      "`VTK_AUTOLOAD_PATH` is set; this is an ancient feature which is no longer "
      "supported due to the security implications. Please post to VTK Discourse "
      "(https://discourse.vtk.org) with your use case if the functionality is "
      "still necessary.");
  }

  if (const char* envPreferences = vtksys::SystemTools::GetEnv("VTK_FACTORY_PREFER"))
  {
    vtkLog(TRACE,
      "Setting vtkObjectFactory preferences from environment variable "
      "VTK_FACTORY_PREFER: "
        << envPreferences);
    vtkObjectFactory::SetPreferences(envPreferences);
  }
}

// Register any factories that are always present in VTK like
// the OpenGL factory, currently this is not done.

void vtkObjectFactory::RegisterDefaults() {}

void vtkObjectFactory::ReHash()
{
  vtkObjectFactory::UnRegisterAllFactories();
  vtkObjectFactory::Init();
}

// initialize class members
vtkObjectFactory::vtkObjectFactory()
{
  this->OverrideArray = nullptr;
  this->OverrideClassNames = nullptr;
  this->SizeOverrideArray = 0;
  this->OverrideArrayLength = 0;
}

// Unload the library and free the path string
vtkObjectFactory::~vtkObjectFactory()
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    delete[] this->OverrideClassNames[i];
    delete[] this->OverrideArray[i].Description;
    delete[] this->OverrideArray[i].OverrideWithName;
    this->OverrideArray[i].Attributes = nullptr;
  }
  delete[] this->OverrideArray;
  delete[] this->OverrideClassNames;
  this->OverrideArray = nullptr;
  this->OverrideClassNames = nullptr;
}

// Add a factory to the registered list
void vtkObjectFactory::RegisterFactory(vtkObjectFactory* factory)
{
  vtkObjectFactory::Init();
  vtkObjectFactory::RegisteredFactories->AddItem(factory);
}

// print ivars to stream
void vtkObjectFactory::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Factory description: " << this->GetDescription() << endl;
  int num = this->GetNumberOfOverrides();
  os << indent << "Factory overrides " << num << " classes:" << endl;
  indent = indent.GetNextIndent();
  for (int i = 0; i < num; i++)
  {
    os << indent << "Class : " << this->GetClassOverrideName(i) << endl;
    os << indent << "Overridden with: " << this->GetClassOverrideWithName(i) << endl;
    os << indent << "Enable flag: " << this->GetEnableFlag(i) << endl;
    os << endl;
  }
}

// Remove a factory from the list of registered factories.
void vtkObjectFactory::UnRegisterFactory(vtkObjectFactory* factory)
{
  vtkObjectFactory::RegisteredFactories->RemoveItem(factory);
}

// unregister all factories and delete the RegisteredFactories list
void vtkObjectFactory::UnRegisterAllFactories()
{
  // do not do anything if this is null
  if (!vtkObjectFactory::RegisteredFactories)
  {
    return;
  }
  vtkCollectionSimpleIterator osit;
  vtkObjectFactory::RegisteredFactories->InitTraversal(osit);
  // delete the factory list and its factories
  vtkObjectFactory::RegisteredFactories->Delete();
  vtkObjectFactory::RegisteredFactories = nullptr;
}

// Register an override function with a factory.
void vtkObjectFactory::RegisterOverride(const char* classOverride, const char* subclass,
  const char* description, int enableFlag, CreateFunction createFunction,
  vtkOverrideAttribute* attributes /*=nullptr*/)
{
  this->GrowOverrideArray();
  int nextIndex = this->OverrideArrayLength;
  this->OverrideArrayLength++;
  char* className = strcpy(new char[strlen(classOverride) + 1], classOverride);
  char* desc = strcpy(new char[strlen(description) + 1], description);
  char* ocn = strcpy(new char[strlen(subclass) + 1], subclass);
  this->OverrideClassNames[nextIndex] = className;
  this->OverrideArray[nextIndex].Description = desc;
  this->OverrideArray[nextIndex].OverrideWithName = ocn;
  this->OverrideArray[nextIndex].EnabledFlag = enableFlag;
  this->OverrideArray[nextIndex].CreateCallback = createFunction;
  this->OverrideArray[nextIndex].Attributes.TakeReference(attributes);
}

// Create an instance of an object
vtkObject* vtkObjectFactory::CreateObject(const char* vtkclassname)
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    if (this->OverrideArray[i].EnabledFlag &&
      strcmp(this->OverrideClassNames[i], vtkclassname) == 0)
    {
      return (*this->OverrideArray[i].CreateCallback)();
    }
  }
  return nullptr;
}

// grow the array if the length is greater than the size.
void vtkObjectFactory::GrowOverrideArray()
{
  if (this->OverrideArrayLength + 1 > this->SizeOverrideArray)
  {
    int newLength = this->OverrideArrayLength + 50;
    OverrideInformation* newArray = new OverrideInformation[newLength];
    char** newNameArray = new char*[newLength];
    for (int i = 0; i < this->OverrideArrayLength; i++)
    {
      newNameArray[i] = this->OverrideClassNames[i];
      newArray[i] = this->OverrideArray[i];
    }
    delete[] this->OverrideClassNames;
    this->OverrideClassNames = newNameArray;
    delete[] this->OverrideArray;
    this->OverrideArray = newArray;
  }
}

int vtkObjectFactory::GetNumberOfOverrides() VTK_FUTURE_CONST
{
  return this->OverrideArrayLength;
}

const char* vtkObjectFactory::GetClassOverrideName(int index) VTK_FUTURE_CONST
{
  return this->OverrideClassNames[index];
}

const char* vtkObjectFactory::GetClassOverrideWithName(int index) VTK_FUTURE_CONST
{
  return this->OverrideArray[index].OverrideWithName;
}

vtkTypeBool vtkObjectFactory::GetEnableFlag(int index) VTK_FUTURE_CONST
{
  return this->OverrideArray[index].EnabledFlag;
}

const char* vtkObjectFactory::GetOverrideDescription(int index) VTK_FUTURE_CONST
{
  return this->OverrideArray[index].Description;
}

// Set the enable flag for a class / subclassName pair
void vtkObjectFactory::SetEnableFlag(
  vtkTypeBool flag, const char* className, const char* subclassName)
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    if (strcmp(this->OverrideClassNames[i], className) == 0)
    {
      // if subclassName is null, then set on className match
      if (!subclassName)
      {
        this->OverrideArray[i].EnabledFlag = flag;
      }
      else
      {
        if (strcmp(this->OverrideArray[i].OverrideWithName, subclassName) == 0)
        {
          this->OverrideArray[i].EnabledFlag = flag;
        }
      }
    }
  }
}

// Get the enable flag for a className/subclassName pair
vtkTypeBool vtkObjectFactory::GetEnableFlag(
  const char* className, const char* subclassName) VTK_FUTURE_CONST
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    if (strcmp(this->OverrideClassNames[i], className) == 0)
    {
      if (strcmp(this->OverrideArray[i].OverrideWithName, subclassName) == 0)
      {
        return this->OverrideArray[i].EnabledFlag;
      }
    }
  }
  return 0;
}

// Get override attributes if any for the factory at the given index.
vtkOverrideAttribute* vtkObjectFactory::GetOverrideAttributes(int index) const
{
  return this->OverrideArray[index].Attributes;
}

// Set the EnabledFlag to 0 for a given classname
void vtkObjectFactory::Disable(const char* className)
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    if (strcmp(this->OverrideClassNames[i], className) == 0)
    {
      this->OverrideArray[i].EnabledFlag = 0;
    }
  }
}

// 1,0 is the class overridden by className
vtkTypeBool vtkObjectFactory::HasOverride(const char* className) VTK_FUTURE_CONST
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    if (strcmp(this->OverrideClassNames[i], className) == 0)
    {
      return 1;
    }
  }
  return 0;
}

// 1,0 is the class overridden by className/subclassName pair
vtkTypeBool vtkObjectFactory::HasOverride(
  const char* className, const char* subclassName) VTK_FUTURE_CONST
{
  for (int i = 0; i < this->OverrideArrayLength; i++)
  {
    if (strcmp(this->OverrideClassNames[i], className) == 0)
    {
      if (strcmp(this->OverrideArray[i].OverrideWithName, subclassName) == 0)
      {
        return 1;
      }
    }
  }
  return 0;
}

vtkObjectFactoryCollection* vtkObjectFactory::GetRegisteredFactories()
{
  if (!vtkObjectFactory::RegisteredFactories)
  {
    vtkObjectFactory::Init();
  }

  return vtkObjectFactory::RegisteredFactories;
}

// 1,0 is the className overridden by any registered factories
vtkTypeBool vtkObjectFactory::HasOverrideAny(const char* className)
{
  vtkObjectFactory* factory;
  vtkCollectionSimpleIterator osit;
  for (vtkObjectFactory::RegisteredFactories->InitTraversal(osit);
       (factory = vtkObjectFactory::RegisteredFactories->GetNextObjectFactory(osit));)
  {
    if (factory->HasOverride(className))
    {
      return 1;
    }
  }
  return 0;
}

// collect up information about current registered factories
void vtkObjectFactory::GetOverrideInformation(
  const char* name, vtkOverrideInformationCollection* ret)
{
  // create the collection to return
  vtkOverrideInformation* overInfo; // info object pointer
  vtkObjectFactory* factory;        // factory pointer for traversal
  vtkCollectionSimpleIterator osit;
  vtkObjectFactory::RegisteredFactories->InitTraversal(osit);
  for (; (factory = vtkObjectFactory::RegisteredFactories->GetNextObjectFactory(osit));)
  {
    for (int i = 0; i < factory->OverrideArrayLength; i++)
    {
      if (strcmp(name, factory->OverrideClassNames[i]) == 0)
      {
        // Create a new override info class
        overInfo = vtkOverrideInformation::New();
        // Set the class name
        overInfo->SetClassOverrideName(factory->OverrideClassNames[i]);
        // Set the override class name
        overInfo->SetClassOverrideWithName(factory->OverrideArray[i].OverrideWithName);
        // Set the Description for the override
        overInfo->SetDescription(factory->OverrideArray[i].Description);
        // Set the factory for the override
        overInfo->SetObjectFactory(factory);
        // Set the override attributes
        overInfo->SetOverrideAttributes(factory->OverrideArray[i].Attributes);
        // add the item to the collection
        ret->AddItem(overInfo);
        overInfo->Delete();
      }
    }
  }
}

// set enable flag for all registered factories for the given className
void vtkObjectFactory::SetAllEnableFlags(vtkTypeBool flag, const char* className)
{
  vtkObjectFactory* factory;
  vtkCollectionSimpleIterator osit;
  for (vtkObjectFactory::RegisteredFactories->InitTraversal(osit);
       (factory = vtkObjectFactory::RegisteredFactories->GetNextObjectFactory(osit));)
  {
    factory->SetEnableFlag(flag, className, nullptr);
  }
}

// set enable flag for the first factory that that
// has an override for className/subclassName pair
void vtkObjectFactory::SetAllEnableFlags(
  vtkTypeBool flag, const char* className, const char* subclassName)
{
  vtkObjectFactory* factory;
  vtkCollectionSimpleIterator osit;
  for (vtkObjectFactory::RegisteredFactories->InitTraversal(osit);
       (factory = vtkObjectFactory::RegisteredFactories->GetNextObjectFactory(osit));)
  {
    factory->SetEnableFlag(flag, className, subclassName);
  }
}

void vtkObjectFactory::CreateAllInstance(const char* vtkclassname, vtkCollection* retList)
{
  vtkObjectFactory* f;
  vtkObjectFactoryCollection* collection = vtkObjectFactory::GetRegisteredFactories();
  vtkCollectionSimpleIterator osit;
  for (collection->InitTraversal(osit); (f = collection->GetNextObjectFactory(osit));)
  {
    vtkObject* o = f->CreateObject(vtkclassname);
    if (o)
    {
      retList->AddItem(o);
      o->Delete();
    }
  }
}

bool vtkObjectFactory::InitializePreferencesFromCommandLineArgs(int& argc, char* argv[])
{
  static const char* prefArg = "--vtk-factory-prefer";
  const auto prefArgLen = strlen(prefArg);
  int outArgc = argc;
  int outArgIndex = 1;
  std::vector<char*> consumedArgs;
  std::string valueString;
  bool foundPrefArg = false;
  for (int iArg = 1; iArg < argc; ++iArg)
  {
    if (argv[iArg] == nullptr)
    {
      vtkGenericWarningMacro("skip argument at pos:" << iArg << " because it is null.");
      continue;
    }
    const std::string currentArg = argv[iArg];
    if (prefArg == currentArg)
    {
      // the value is in the next argument
      consumedArgs.emplace_back(argv[iArg]);
      outArgc--;
      iArg++;
      foundPrefArg = true;
      if (iArg < argc)
      {
        consumedArgs.emplace_back(argv[iArg]);
        outArgc--;
        valueString = argv[iArg] ? argv[iArg] : "";
      }
    }
    else if (currentArg.find(prefArg + std::string("=")) == 0)
    {
      // the value is in the same argument after '='
      consumedArgs.emplace_back(argv[iArg]);
      outArgc--;
      foundPrefArg = true;
      valueString = currentArg.substr(prefArgLen + 1);
    }
    else
    {
      // keep this argument
      argv[outArgIndex++] = argv[iArg];
    }
  }
  // validate valueString format
  // expected format "keyA=valueA1,valueA2,...;keyB=valueB1,valueB2,...;..."
  // minimal validation: check for '=' in each preference
  if (foundPrefArg)
  {
    if (valueString.empty())
    {
      vtkGenericWarningMacro("Empty value provided for " << prefArg << " argument.");
      return false;
    }
    const auto preferences = vtksys::SystemTools::SplitString(valueString, ';');
    bool valid = true;
    for (const auto& preference : preferences)
    {
      vtkLog(TRACE, "Validating preference: '" << preference << "'");
      const auto keyValues = vtksys::SystemTools::SplitString(preference, '=');
      if (keyValues.size() != 2)
      {
        vtkGenericWarningMacro("Invalid format for vtk-factory-prefer: '"
          << preference << "'. Expected format 'key=value1,value2,...;anotherKey=...'");
        valid = false;
        break;
      }
      const auto& key = keyValues[0];
      const auto values = vtksys::SystemTools::SplitString(keyValues[1], ',');
      if (values.empty())
      {
        vtkGenericWarningMacro("Invalid format for vtk-factory-prefer: '"
          << preference << "'. At least one value expected for key '" << key << "'");
        valid = false;
        break;
      }
    }
    if (valid)
    {
      vtkLog(
        TRACE, "Setting vtkObjectFactory preferences from command line argument: " << valueString);
      vtkObjectFactory::SetPreferences(valueString);
      // nullify argv[outArgc] to mark end of arguments
      argv[outArgc] = nullptr;
      // update argv[outArgc:argc] with consumed arguments so caller can free them if needed.
      for (std::size_t i = 0; i < consumedArgs.size(); ++i)
      {
        const std::size_t dstOffset =
          outArgc + i + 1; // +1 so that null terminator is not overwritten
        if (dstOffset > static_cast<std::size_t>(argc))
        {
          vtkGenericWarningMacro("Not enough space in argv to store consumed argument.");
          break;
        }
        argv[dstOffset] = consumedArgs[i];
      }
      argc = outArgc;
      return true;
    }
  }
  return false;
}

void vtkObjectFactory::SetPreferences(std::string preferences)
{
  vtkObjectFactory::Preferences() = std::move(preferences);
}

std::string vtkObjectFactory::GetPreferences()
{
  return vtkObjectFactory::Preferences();
}
VTK_ABI_NAMESPACE_END
